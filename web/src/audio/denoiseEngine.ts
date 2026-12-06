import { getAutoInputGainLinear } from "./audioInputBoost";
import { ASSET_VERSION, INPUT_SOURCES, type InputSource } from "./const";

export interface DenoiseParams {
  enabled: boolean;
  wet: number;
  gain: number;
  modelId: number;
  outputLatencyMs: number;
}

export interface MeterMessage {
  inputRms: number;
  outputRms: number;
  sampleRate: number;
  inputScope: Float32Array;
  outputScope: Float32Array;
}

export interface DeviceState {
  inputs: MediaDeviceInfo[];
  outputs: MediaDeviceInfo[];
  canSelectOutput: boolean;
}

export interface EngineCallbacks {
  onRunningChange: (running: boolean) => void;
  onDevices: (devices: DeviceState) => void;
  onMeters: (data: MeterMessage) => void;
  onInputDeviceUnavailable: () => void;
  onOutputDeviceUnavailable: () => void;
}

export interface EngineInitialState {
  source: InputSource;
  inputDeviceId: string;
  outputDeviceId: string;
  inputFile: File | null;
  params: DenoiseParams;
}

type WasmTarget = "cw" | "voice";

const WASM_FILE_BY_TARGET: Record<WasmTarget, string> = {
  cw: "denoise-cw.wasm",
  voice: "denoise-voice.wasm",
};

function wasmTargetForModelId(modelId: number): WasmTarget {
  return modelId === 1 || modelId === 2 ? "voice" : "cw";
}

/**
 * Owns the Web Audio graph, the denoise AudioWorklet and the output routing.
 * Ported from the original vanilla `app.js`; the React layer drives it through
 * the setters and reads results via the callbacks.
 */
export class DenoiseEngine {
  private readonly callbacks: EngineCallbacks;
  private readonly monitor: HTMLAudioElement;

  private source: InputSource;
  private inputDeviceId: string;
  private outputDeviceId: string;
  private inputFile: File | null;
  private params: DenoiseParams;

  private audioContext: AudioContext | null = null;
  private mediaStream: MediaStream | null = null;
  private sourceNode: MediaStreamAudioSourceNode | MediaElementAudioSourceNode | null = null;
  private fileElement: HTMLAudioElement | null = null;
  private fileObjectUrl: string | null = null;
  private inputGainNode: GainNode | null = null;
  private workletNode: AudioWorkletNode | null = null;
  private destinationNode: MediaStreamAudioDestinationNode | null = null;
  private meterRaf: number | null = null;
  private wasmBytesPromises = new Map<WasmTarget, Promise<ArrayBuffer>>();
  private currentWasmTarget: WasmTarget | null = null;
  private audioInputs: MediaDeviceInfo[] = [];

  constructor(callbacks: EngineCallbacks, initial: EngineInitialState) {
    this.callbacks = callbacks;
    this.source = initial.source;
    this.inputDeviceId = initial.inputDeviceId;
    this.outputDeviceId = initial.outputDeviceId;
    this.inputFile = initial.inputFile;
    this.params = initial.params;

    this.monitor = document.createElement("audio");
    this.monitor.autoplay = true;
    this.monitor.setAttribute("playsinline", "");
    this.monitor.style.display = "none";
  }

  get isRunning(): boolean {
    return this.workletNode !== null;
  }

  private canSelectOutputDevice(): boolean {
    const canSetAudioContextSink =
      typeof AudioContext !== "undefined" &&
      typeof (AudioContext.prototype as { setSinkId?: unknown }).setSinkId === "function";
    return (
      typeof (this.monitor as { setSinkId?: unknown }).setSinkId === "function" ||
      canSetAudioContextSink
    );
  }

  async enumerateDevices(): Promise<void> {
    const devices = await navigator.mediaDevices.enumerateDevices();
    this.audioInputs = devices.filter((device) => device.kind === "audioinput");
    this.callbacks.onDevices({
      inputs: this.audioInputs,
      outputs: devices.filter((device) => device.kind === "audiooutput"),
      canSelectOutput: this.canSelectOutputDevice(),
    });
  }

  setParams(params: DenoiseParams): void {
    const nextWasmTarget = wasmTargetForModelId(params.modelId);
    this.params = params;
    if (this.isRunning && this.currentWasmTarget !== null && nextWasmTarget !== this.currentWasmTarget) {
      void this.restart();
      return;
    }
    this.postParams();
  }

  setSource(source: InputSource): void {
    if (this.source === source) return;
    this.source = source;
    if (this.isRunning) void this.restart();
  }

  setInputDeviceId(deviceId: string): void {
    if (this.inputDeviceId === deviceId) return;
    this.inputDeviceId = deviceId;
    if (this.isRunning) void this.restart();
  }

  setInputFile(file: File | null): void {
    if (this.inputFile === file) return;
    this.inputFile = file;
    if (this.isRunning && this.source === INPUT_SOURCES.audioFile) void this.restart();
  }

  setOutputDeviceId(deviceId: string): void {
    if (this.outputDeviceId === deviceId) return;
    this.outputDeviceId = deviceId;
    if (this.isRunning) {
      this.connectOutputRoute().catch((error) => this.fail(error));
    }
  }

  private postParams(): void {
    if (!this.workletNode) return;
    this.workletNode.port.postMessage({
      type: "params",
      enabled: this.params.enabled,
      wet: this.params.wet,
      gain: this.params.gain,
      modelId: this.params.modelId,
      outputLatencyMs: this.params.outputLatencyMs,
    });
  }

  private loadWasmBytes(target: WasmTarget): Promise<ArrayBuffer> {
    let promise = this.wasmBytesPromises.get(target);
    if (!promise) {
      const url = `${import.meta.env.BASE_URL}${WASM_FILE_BY_TARGET[target]}?v=${ASSET_VERSION}`;
      promise = fetch(url).then((response) => {
        if (!response.ok) throw new Error(`WASM load failed: ${response.status}`);
        return response.arrayBuffer();
      });
      this.wasmBytesPromises.set(target, promise);
    }
    return promise;
  }

  private fail(error: unknown): void {
    console.error(error);
    this.stop();
  }

  start(): void {
    this.startInternal().catch((error) => this.fail(error));
  }

  private async restart(): Promise<void> {
    try {
      await this.startInternal();
    } catch (error) {
      this.fail(error);
    }
  }

  private async startInternal(): Promise<void> {
    this.stop();
    const inputSource = this.source;
    const wasmTarget = wasmTargetForModelId(this.params.modelId);

    this.audioContext = new AudioContext({ latencyHint: "playback" });
    const wasmBytes = await this.loadWasmBytes(wasmTarget);
    await this.audioContext.audioWorklet.addModule(
      `${import.meta.env.BASE_URL}denoise-worklet.js?v=${ASSET_VERSION}`,
    );

    this.sourceNode = await this.createSourceNode(inputSource, this.audioContext);
    this.workletNode = new AudioWorkletNode(this.audioContext, "denoise-worklet", {
      numberOfInputs: 1,
      numberOfOutputs: 1,
      outputChannelCount: [1],
      processorOptions: {
        wasmBytes,
        modelId: this.params.modelId,
        outputLatencyMs: this.params.outputLatencyMs,
      },
    });
    this.currentWasmTarget = wasmTarget;
    this.workletNode.port.onmessage = (event) => this.handleWorkletMessage(event);

    // iOS built-in mics capture very quietly; boost them before denoising.
    // Returns 1 (no boost) off Apple mobile or for external inputs.
    const inputBoost =
      inputSource === INPUT_SOURCES.microphone
        ? getAutoInputGainLinear(this.mediaStream, this.inputDeviceId, this.audioInputs)
        : 1;
    if (inputBoost !== 1) {
      this.inputGainNode = this.audioContext.createGain();
      this.inputGainNode.gain.value = inputBoost;
      this.sourceNode.connect(this.inputGainNode);
      this.inputGainNode.connect(this.workletNode);
    } else {
      this.sourceNode.connect(this.workletNode);
    }
    await this.connectOutputRoute();
    await this.playInputFileIfNeeded(inputSource);

    // Drive scope/meter updates off the display refresh so the waterfall
    // scrolls smoothly instead of jumping ~10 times per second.
    const pump = () => {
      this.requestMeters();
      this.meterRaf = requestAnimationFrame(pump);
    };
    this.meterRaf = requestAnimationFrame(pump);
    this.postParams();
    this.callbacks.onRunningChange(true);
  }

  private async createSourceNode(
    inputSource: InputSource,
    audioContext: AudioContext,
  ): Promise<MediaStreamAudioSourceNode | MediaElementAudioSourceNode> {
    if (inputSource === INPUT_SOURCES.audioFile) {
      return this.createFileAudioSource(audioContext);
    }

    this.mediaStream = await this.createInputStream();
    this.addInputEndedHandlers(this.mediaStream);
    await this.enumerateDevices();
    return audioContext.createMediaStreamSource(this.mediaStream);
  }

  private async createInputStream(): Promise<MediaStream> {
    const audio: MediaTrackConstraints = {
      echoCancellation: false,
      noiseSuppression: false,
      autoGainControl: false,
      channelCount: 1,
    };
    if (!this.inputDeviceId) return navigator.mediaDevices.getUserMedia({ audio });
    try {
      return await navigator.mediaDevices.getUserMedia({
        audio: { ...audio, deviceId: { exact: this.inputDeviceId } },
      });
    } catch (error) {
      // A persisted device id goes stale when the device is unplugged or the
      // browser rotates ids; fall back to the default input and forget it.
      if (!(error instanceof DOMException && error.name === "OverconstrainedError")) throw error;
      this.inputDeviceId = "";
      this.callbacks.onInputDeviceUnavailable();
      return navigator.mediaDevices.getUserMedia({ audio });
    }
  }

  private async createFileAudioSource(
    audioContext: AudioContext,
  ): Promise<MediaElementAudioSourceNode> {
    if (!this.inputFile) {
      throw new Error("no audio file selected");
    }

    this.fileObjectUrl = URL.createObjectURL(this.inputFile);
    this.fileElement = document.createElement("audio");
    this.fileElement.src = this.fileObjectUrl;
    this.fileElement.loop = true;
    this.fileElement.preload = "auto";
    this.fileElement.setAttribute("playsinline", "");

    const sourceNode = audioContext.createMediaElementSource(this.fileElement);
    return sourceNode;
  }

  private async playInputFileIfNeeded(inputSource: InputSource): Promise<void> {
    if (inputSource !== INPUT_SOURCES.audioFile) return;
    await this.fileElement?.play();
  }

  private addInputEndedHandlers(stream: MediaStream): void {
    const stopIfCurrent = () => {
      if (this.mediaStream === stream) this.stop();
    };
    stream.getTracks().forEach((track) => {
      track.addEventListener("ended", stopIfCurrent, { once: true });
    });
  }

  private disconnectOutputRoute(): void {
    if (this.workletNode) {
      try {
        this.workletNode.disconnect();
      } catch {
        // The route may already be disconnected while switching devices or stopping.
      }
    }
    if (this.destinationNode) {
      this.destinationNode.disconnect();
      this.destinationNode = null;
    }
    this.monitor.pause();
    this.monitor.srcObject = null;
  }

  private async connectOutputRoute(): Promise<void> {
    if (!this.audioContext || !this.workletNode) return;

    this.disconnectOutputRoute();

    const outputDeviceId = this.outputDeviceId;
    const contextWithSink = this.audioContext as AudioContext & {
      setSinkId?: (id: string) => Promise<void>;
    };
    if (!outputDeviceId || typeof contextWithSink.setSinkId === "function") {
      if (typeof contextWithSink.setSinkId === "function") {
        await this.setSinkIdOrDefault((id) => contextWithSink.setSinkId!(id), outputDeviceId);
      }
      this.workletNode.connect(this.audioContext.destination);
      await this.audioContext.resume();
      return;
    }

    this.destinationNode = this.audioContext.createMediaStreamDestination();
    this.workletNode.connect(this.destinationNode);
    this.monitor.srcObject = this.destinationNode.stream;
    const monitorWithSink = this.monitor as HTMLAudioElement & {
      setSinkId?: (id: string) => Promise<void>;
    };
    if (typeof monitorWithSink.setSinkId === "function") {
      await this.setSinkIdOrDefault((id) => monitorWithSink.setSinkId!(id), outputDeviceId);
    }
    await this.monitor.play();
  }

  private async setSinkIdOrDefault(
    setSinkId: (id: string) => Promise<void>,
    outputDeviceId: string,
  ): Promise<void> {
    try {
      await setSinkId(outputDeviceId);
    } catch (error) {
      // Same as the input: a persisted output id can go stale. Use the default.
      if (!(error instanceof DOMException && error.name === "NotFoundError")) throw error;
      this.outputDeviceId = "";
      this.callbacks.onOutputDeviceUnavailable();
      await setSinkId("");
    }
  }

  private requestMeters(): void {
    if (!this.workletNode) return;
    this.workletNode.port.postMessage({ type: "meter" });
  }

  private handleWorkletMessage(event: MessageEvent): void {
    const data = event.data;
    if (data.type === "meter") {
      this.callbacks.onMeters(data as MeterMessage);
    } else if (data.type === "ready") {
      this.postParams();
    } else if (data.type === "error") {
      console.error("denoise worklet error:", data.message);
    }
  }

  stop(): void {
    if (this.meterRaf !== null) {
      cancelAnimationFrame(this.meterRaf);
      this.meterRaf = null;
    }
    if (this.sourceNode) this.sourceNode.disconnect();
    if (this.inputGainNode) this.inputGainNode.disconnect();
    this.disconnectOutputRoute();
    if (this.mediaStream) this.mediaStream.getTracks().forEach((track) => track.stop());
    this.stopFileElement();
    if (this.audioContext) void this.audioContext.close();

    this.sourceNode = null;
    this.inputGainNode = null;
    this.workletNode = null;
    this.destinationNode = null;
    this.mediaStream = null;
    this.audioContext = null;
    this.currentWasmTarget = null;
    this.monitor.srcObject = null;

    this.callbacks.onRunningChange(false);
  }

  private stopFileElement(): void {
    if (this.fileElement) {
      this.fileElement.pause();
      this.fileElement.removeAttribute("src");
      this.fileElement.load();
      this.fileElement = null;
    }
    if (this.fileObjectUrl) {
      URL.revokeObjectURL(this.fileObjectUrl);
      this.fileObjectUrl = null;
    }
  }

  dispose(): void {
    this.stop();
  }
}
