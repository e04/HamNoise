import { useCallback, useEffect, useRef, useState } from "react";
import {
  DenoiseEngine,
  type DeviceState,
  type MeterMessage,
} from "../audio/denoiseEngine";
import { WaterfallScope } from "../audio/waterfallScope";
import {
  INPUT_SOURCES,
  DEFAULT_OUTPUT_BUFFER_MS,
  MAX_OUTPUT_BUFFER_MS,
  MIN_OUTPUT_BUFFER_MS,
  MODEL_OPTIONS,
  dbFromRms,
  meterWidth,
  type InputSource,
  type ModelId,
} from "../audio/const";
import { usePersistedState } from "./usePersistedState";

const isInputSource = (value: unknown): value is InputSource =>
  value === INPUT_SOURCES.microphone || value === INPUT_SOURCES.audioFile;
const isString = (value: unknown): value is string => typeof value === "string";
const isModelId = (value: unknown): value is ModelId =>
  MODEL_OPTIONS.some((option) => option.value === value);
const isBoolean = (value: unknown): value is boolean => typeof value === "boolean";
const isUnitRange = (value: unknown): value is number =>
  typeof value === "number" && value >= 0 && value <= 1;
const isGainRange = (value: unknown): value is number =>
  typeof value === "number" && value >= 0 && value <= 2;
const isOutputBufferMs = (value: unknown): value is number =>
  typeof value === "number" &&
  value >= MIN_OUTPUT_BUFFER_MS &&
  value <= MAX_OUTPUT_BUFFER_MS;

const EMPTY_DEVICES: DeviceState = { inputs: [], outputs: [], canSelectOutput: false };

export function useDenoise() {
  const engineRef = useRef<DenoiseEngine | null>(null);
  const inputScopeRef = useRef<WaterfallScope | null>(null);
  const outputScopeRef = useRef<WaterfallScope | null>(null);
  const lastMeterPaintRef = useRef(0);

  const [running, setRunning] = useState(false);
  const [devices, setDevices] = useState<DeviceState>(EMPTY_DEVICES);
  const [inputLevel, setInputLevel] = useState(0);
  const [outputLevel, setOutputLevel] = useState(0);
  const [inputFile, setInputFile] = useState<File | null>(null);
  const [supported] = useState(() => Boolean(navigator.mediaDevices?.getUserMedia));

  const [source, setSource] = usePersistedState<InputSource>(
    "source",
    INPUT_SOURCES.microphone,
    isInputSource,
  );
  const [inputDeviceId, setInputDeviceId] = usePersistedState("inputDeviceId", "", isString);
  const [outputDeviceId, setOutputDeviceId] = usePersistedState("outputDeviceId", "", isString);
  const [modelId, setModelId] = usePersistedState<ModelId>("modelId", 0, isModelId);
  const [legacyCw, setLegacyCw] = usePersistedState<boolean>("legacyCw", false, isBoolean);
  const [legacyVoice, setLegacyVoice] = usePersistedState<boolean>("legacyVoice", false, isBoolean);
  const [wet, setWet] = usePersistedState<number>("wet", 1, isUnitRange);
  const [gain, setGain] = usePersistedState<number>("gain", 1, isGainRange);
  const [outputBufferMs, setOutputBufferMs] = usePersistedState<number>(
    "outputBufferMs",
    DEFAULT_OUTPUT_BUFFER_MS,
    isOutputBufferMs,
  );
  const effectiveModelId = modelId === 0 && !legacyCw ? 3 : modelId === 2 && legacyVoice ? 1 : modelId;

  // Create the engine once. It captures the initial persisted values; later
  // changes are pushed through the sync effects below.
  useEffect(() => {
    const engine = new DenoiseEngine(
      {
        onRunningChange: setRunning,
        onDevices: setDevices,
        onInputDeviceUnavailable: () => setInputDeviceId(""),
        onOutputDeviceUnavailable: () => setOutputDeviceId(""),
        onMeters: (data: MeterMessage) => {
          // The pump runs at display refresh (~60Hz) for a smooth waterfall, but
          // the meter bars only need ~15Hz (the 70ms CSS transition smooths the
          // rest), so throttle the React state updates to avoid 60 re-renders/s.
          const now = performance.now();
          if (now - lastMeterPaintRef.current >= 66) {
            lastMeterPaintRef.current = now;
            setInputLevel(meterWidth(dbFromRms(data.inputRms)));
            setOutputLevel(meterWidth(dbFromRms(data.outputRms)));
          }
          inputScopeRef.current?.append(data.inputScope, data.sampleRate);
          outputScopeRef.current?.append(data.outputScope, data.sampleRate);
        },
      },
      {
        source,
        inputDeviceId,
        outputDeviceId,
        inputFile,
        // Denoising is always on; the worklet still expects an `enabled` flag.
        params: { enabled: true, wet, gain, modelId: effectiveModelId, outputLatencyMs: outputBufferMs },
      },
    );
    engineRef.current = engine;

    if (supported) {
      engine.enumerateDevices().catch((error) => console.error(error));
      navigator.mediaDevices.addEventListener("devicechange", onDeviceChange);
    }

    function onDeviceChange() {
      engine.enumerateDevices().catch(() => undefined);
    }

    return () => {
      navigator.mediaDevices.removeEventListener("devicechange", onDeviceChange);
      engine.dispose();
      engineRef.current = null;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useEffect(() => {
    engineRef.current?.setParams({
      enabled: true,
      wet,
      gain,
      modelId: effectiveModelId,
      outputLatencyMs: outputBufferMs,
    });
  }, [wet, gain, effectiveModelId, outputBufferMs]);

  useEffect(() => {
    engineRef.current?.setSource(source);
  }, [source]);

  useEffect(() => {
    engineRef.current?.setInputDeviceId(inputDeviceId);
  }, [inputDeviceId]);

  useEffect(() => {
    engineRef.current?.setInputFile(inputFile);
  }, [inputFile]);

  useEffect(() => {
    engineRef.current?.setOutputDeviceId(outputDeviceId);
  }, [outputDeviceId]);

  const start = useCallback(() => engineRef.current?.start(), []);
  const stop = useCallback(() => engineRef.current?.stop(), []);

  const registerInputScope = useCallback((canvas: HTMLCanvasElement | null) => {
    inputScopeRef.current = canvas ? new WaterfallScope(canvas) : null;
  }, []);
  const registerOutputScope = useCallback((canvas: HTMLCanvasElement | null) => {
    outputScopeRef.current = canvas ? new WaterfallScope(canvas) : null;
  }, []);

  return {
    running,
    supported,
    devices,
    inputLevel,
    outputLevel,
    source,
    setSource,
    inputDeviceId,
    setInputDeviceId,
    inputFileName: inputFile?.name ?? "",
    setInputFile,
    outputDeviceId,
    setOutputDeviceId,
    modelId,
    setModelId,
    legacyCw,
    setLegacyCw,
    legacyVoice,
    setLegacyVoice,
    wet,
    setWet,
    gain,
    setGain,
    outputBufferMs,
    setOutputBufferMs,
    start,
    stop,
    registerInputScope,
    registerOutputScope,
  };
}
