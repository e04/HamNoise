const DOWNSAMPLE_FILTER_RADIUS = 16;
const UPSAMPLE_FILTER_RADIUS = 8;
const RESAMPLER_PHASES = 64;
const RENDER_QUANTUM_SAMPLES = 128;
const DEFAULT_OUTPUT_LATENCY_MS = 90;
const MIN_OUTPUT_LATENCY_MS = 15;
const MAX_OUTPUT_LATENCY_MS = 240;
const OUTPUT_RAMP_SECONDS = 0.03;
const MODEL_FADE_SECONDS = 0.08;
const MAX_QUEUED_SPEC_FRAMES = 32;

class Fifo {
  constructor(capacity) {
    this.values = new Float32Array(capacity);
    this.capacity = capacity;
    this.readIndex = 0;
    this.writeIndex = 0;
    this.lengthValue = 0;
  }

  push(value) {
    if (this.lengthValue >= this.capacity) {
      this.readIndex = (this.readIndex + 1) % this.capacity;
      this.lengthValue -= 1;
    }
    this.values[this.writeIndex] = Number.isFinite(value) ? value : 0;
    this.writeIndex = (this.writeIndex + 1) % this.capacity;
    this.lengthValue += 1;
  }

  shift() {
    if (this.lengthValue <= 0) return 0;
    const value = this.values[this.readIndex];
    this.readIndex = (this.readIndex + 1) % this.capacity;
    this.lengthValue -= 1;
    return value;
  }

  get length() {
    return this.lengthValue;
  }

  clear() {
    this.readIndex = 0;
    this.writeIndex = 0;
    this.lengthValue = 0;
  }
}

class SpectrumQueue {
  constructor(bins, maxFrames) {
    this.bins = bins;
    this.maxFrames = maxFrames;
    this.data = new Uint8Array(bins * maxFrames);
    this.count = 0;
  }

  pushFloat(specView) {
    if (this.count >= this.maxFrames) {
      // Drop oldest frame to keep latency bounded
      this.data.copyWithin(0, this.bins, this.count * this.bins);
      this.count -= 1;
    }
    const offset = this.count * this.bins;
    const bins = this.bins;
    for (let i = 0; i < bins; i += 1) {
      const v = specView[i];
      const q = v <= 0 ? 0 : v >= 1 ? 255 : (v * 255 + 0.5) | 0;
      this.data[offset + i] = q;
    }
    this.count += 1;
  }

  drain() {
    const out = this.data.slice(0, this.count * this.bins);
    this.count = 0;
    return out;
  }

  clear() {
    this.count = 0;
  }
}

// Precomputed polyphase windowed-sinc FIR resampler with zero per-sample trig
// calls and a fixed Float32Array ring buffer (zero GC pressure).
class PolyphaseResampler {
  constructor(fromRate, toRate, onSample, radius) {
    this.fromRate = fromRate;
    this.toRate = toRate;
    this.onSample = onSample;
    this.radius = radius;
    this.taps = radius * 2 + 1;
    this.step = fromRate / toRate;
    this.position = 0;
    this.baseIndex = -radius;

    // Power-of-two ring buffer large enough for history + render quantum
    let cap = 256;
    const minCap = this.taps * 4 + 512;
    while (cap < minCap) cap <<= 1;
    this.ringMask = cap - 1;
    this.ring = new Float32Array(cap);
    this.totalWritten = radius; // initial leading zeros

    const cutoff = Math.min(fromRate, toRate) * 0.46;
    const cutoffNorm = cutoff / fromRate;

    this.phases = RESAMPLER_PHASES;
    this.table = new Float32Array(this.phases * this.taps);

    for (let p = 0; p < this.phases; p += 1) {
      const frac = p / this.phases;
      const base = p * this.taps;
      let weightSum = 0;
      for (let k = -radius; k <= radius; k += 1) {
        const distance = frac - k;
        const absDistance = Math.abs(distance);
        let weight = 0;
        if (absDistance <= radius) {
          const sincArg = 2 * cutoffNorm * distance;
          const sinc =
            Math.abs(sincArg) < 1e-8
              ? 1
              : Math.sin(Math.PI * sincArg) / (Math.PI * sincArg);
          const x = absDistance / radius;
          const win =
            0.42 +
            0.5 * Math.cos(Math.PI * x) +
            0.08 * Math.cos(2 * Math.PI * x);
          weight = 2 * cutoffNorm * sinc * win;
        }
        this.table[base + k + radius] = weight;
        weightSum += weight;
      }
      if (Math.abs(weightSum) > 1e-8) {
        const inv = 1 / weightSum;
        for (let i = 0; i < this.taps; i += 1) {
          this.table[base + i] *= inv;
        }
      }
    }
  }

  process(input) {
    const ring = this.ring;
    const mask = this.ringMask;
    let written = this.totalWritten;
    for (let i = 0; i < input.length; i += 1) {
      ring[written & mask] = input[i];
      written += 1;
    }
    this.totalWritten = written;

    const lastIndex = this.baseIndex + written - 1;
    const radius = this.radius;
    const taps = this.taps;
    const phases = this.phases;
    const table = this.table;
    const baseIndex = this.baseIndex;
    const step = this.step;
    let pos = this.position;

    while (pos + radius <= lastIndex) {
      const center = Math.floor(pos);
      const frac = pos - center;
      let phaseIdx = Math.floor(frac * phases + 0.5);
      let centerAdj = center;
      if (phaseIdx >= phases) {
        phaseIdx = 0;
        centerAdj += 1;
      }
      const coeffBase = phaseIdx * taps;
      const ringStart = centerAdj - radius - baseIndex;
      let acc = 0;
      for (let t = 0; t < taps; t += 1) {
        acc += ring[(ringStart + t) & mask] * table[coeffBase + t];
      }
      this.onSample(acc);
      pos += step;
    }

    this.position = pos;
  }

  reset() {
    this.ring.fill(0);
    this.position = 0;
    this.baseIndex = -this.radius;
    this.totalWritten = this.radius;
  }
}

class DenoiseWorklet extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.enabled = true;
    this.gain = 1;
    const initialModelId = Number(options?.processorOptions?.modelId);
    this.modelId = Number.isInteger(initialModelId) ? initialModelId : 0;
    const initialOutputLatencyMs = Number(options?.processorOptions?.outputLatencyMs);
    this.outputLatencyMs = this.clampOutputLatencyMs(initialOutputLatencyMs);
    this.ready = false;
    this.error = null;
    this.denoiseRate = 9600;
    this.hopLength = 96;
    this.inputBins = 193;
    this.hopFill = 0;
    this.inputRms = 0;
    this.outputRms = 0;
    this.inputHop = null;
    this.outputHop = null;
    this.inSpecView = null;
    this.outSpecView = null;
    this.resampleInput = new Float32Array(this.hopLength);
    this.outputQueue = new Fifo(Math.max(16384, Math.ceil(sampleRate * 2)));
    this.dryDelayQueue = new Fifo(16384);
    this.dryDelaySamples = 0;
    this.downsampler = new PolyphaseResampler(
      sampleRate,
      this.denoiseRate,
      (sample) => this.acceptDenoiseSample(sample),
      DOWNSAMPLE_FILTER_RADIUS,
    );
    this.upsampler = new PolyphaseResampler(
      this.denoiseRate,
      sampleRate,
      (sample) => this.outputQueue.push(sample),
      UPSAMPLE_FILTER_RADIUS,
    );
    this.outputPrimed = false;
    this.outputLatencySamples = this.calculateOutputLatencySamples();
    this.outputRampSamples = this.calculateOutputRampSamples();
    this.outputRampRemaining = 0;
    this.modelFadeSamples = this.calculateModelFadeSamples();
    this.modelFadeRemaining = this.modelFadeSamples;
    this.lastOutputSample = 0;
    this.inSpecQueue = new SpectrumQueue(this.inputBins, MAX_QUEUED_SPEC_FRAMES);
    this.outSpecQueue = new SpectrumQueue(this.inputBins, MAX_QUEUED_SPEC_FRAMES);
    this.wasmBytes = options?.processorOptions?.wasmBytes ?? null;

    this.port.onmessage = (event) => this.handleMessage(event.data);
    this.loadWasm();
  }

  async loadWasm() {
    try {
      if (!this.wasmBytes) {
        throw new Error("denoise wasm bytes were not provided");
      }
      const result = await WebAssembly.instantiate(this.wasmBytes, {
        env: {
          memory: new WebAssembly.Memory({ initial: 256 }),
          emscripten_notify_memory_growth: () => {},
        },
        wasi_snapshot_preview1: {
          proc_exit: () => {},
        },
      });

      this.exports = result.instance.exports;
      const status = this.exports.denoise_web_init();
      if (status !== 0) throw new Error(`denoise init failed: ${status}`);
      if (typeof this.exports.denoise_web_set_model === "function") {
        const modelStatus = this.exports.denoise_web_set_model(this.modelId);
        if (modelStatus !== 0) throw new Error(`model select failed: ${modelStatus}`);
      }

      this.denoiseRate = this.exports.denoise_web_sample_rate();
      this.refreshWasmViews();
      this.downsampler = new PolyphaseResampler(
        sampleRate,
        this.denoiseRate,
        (sample) => this.acceptDenoiseSample(sample),
        DOWNSAMPLE_FILTER_RADIUS,
      );
      this.upsampler = new PolyphaseResampler(
        this.denoiseRate,
        sampleRate,
        (sample) => this.outputQueue.push(sample),
        UPSAMPLE_FILTER_RADIUS,
      );
      this.outputQueue.clear();
      this.inSpecQueue.clear();
      this.outSpecQueue.clear();
      this.resetDryDelay();
      this.outputPrimed = false;
      this.outputLatencySamples = this.calculateOutputLatencySamples();
      this.outputRampSamples = this.calculateOutputRampSamples();
      this.outputRampRemaining = 0;
      this.modelFadeSamples = this.calculateModelFadeSamples();
      this.modelFadeRemaining = this.modelFadeSamples;
      this.lastOutputSample = 0;
      this.ready = true;
      this.port.postMessage({ type: "ready" });
    } catch (error) {
      this.error = error;
      this.port.postMessage({ type: "error", message: error.message || String(error) });
    }
  }

  handleMessage(data) {
    if (data.type === "params") {
      const prevEnabled = this.enabled;
      this.enabled = Boolean(data.enabled);
      if (this.enabled && !prevEnabled) {
        this.startModelFade();
      }
      this.gain = Math.max(0, Math.min(2, Number(data.gain)));
      this.setOutputLatencyMs(data.outputLatencyMs);
      const nextModelId = Number(data.modelId);
      if (Number.isInteger(nextModelId) && nextModelId !== this.modelId) {
        this.modelId = nextModelId;
        if (this.ready && typeof this.exports?.denoise_web_set_model === "function") {
          const status = this.exports.denoise_web_set_model(this.modelId);
          if (status !== 0) {
            this.port.postMessage({ type: "error", message: `model select failed: ${status}` });
          } else {
            this.refreshWasmViews();
            this.resetStreamingState();
            this.startModelFade();
          }
        }
      }
    } else if (data.type === "meter") {
      const inputSpecFrames = this.inSpecQueue.drain();
      const outputSpecFrames = this.outSpecQueue.drain();
      this.port.postMessage(
        {
          type: "meter",
          inputRms: this.inputRms,
          outputRms: this.outputRms,
          sampleRate,
          specBins: this.inputBins,
          inputSpecFrames,
          outputSpecFrames,
        },
        [inputSpecFrames.buffer, outputSpecFrames.buffer],
      );
    }
  }

  clampOutputLatencyMs(value) {
    if (!Number.isFinite(value)) return DEFAULT_OUTPUT_LATENCY_MS;
    return Math.max(MIN_OUTPUT_LATENCY_MS, Math.min(MAX_OUTPUT_LATENCY_MS, value));
  }

  setOutputLatencyMs(value) {
    const nextLatencyMs = this.clampOutputLatencyMs(Number(value));
    if (nextLatencyMs === this.outputLatencyMs) return;
    this.outputLatencyMs = nextLatencyMs;
    this.outputLatencySamples = this.calculateOutputLatencySamples();
    if (this.outputQueue.length < this.outputLatencySamples) {
      this.outputPrimed = false;
      this.outputRampRemaining = 0;
    }
  }

  startModelFade() {
    this.modelFadeSamples = this.calculateModelFadeSamples();
    this.modelFadeRemaining = this.modelFadeSamples;
  }

  refreshWasmViews() {
    this.denoiseRate = this.exports.denoise_web_sample_rate();
    this.hopLength = this.exports.denoise_web_hop_length();
    this.inputBins = this.exports.denoise_web_input_bins();
    this.resampleInput = new Float32Array(this.hopLength);
    this.inSpecQueue = new SpectrumQueue(this.inputBins, MAX_QUEUED_SPEC_FRAMES);
    this.outSpecQueue = new SpectrumQueue(this.inputBins, MAX_QUEUED_SPEC_FRAMES);

    const memory = this.exports.memory;
    const inputPtr = this.exports.denoise_web_input_ptr();
    const outputPtr = this.exports.denoise_web_output_ptr();
    this.inputHop = new Float32Array(memory.buffer, inputPtr, this.hopLength);
    this.outputHop = new Float32Array(memory.buffer, outputPtr, this.hopLength);
    if (typeof this.exports.denoise_web_in_spec_ptr === "function") {
      const inSpecPtr = this.exports.denoise_web_in_spec_ptr();
      const outSpecPtr = this.exports.denoise_web_out_spec_ptr();
      this.inSpecView = new Float32Array(memory.buffer, inSpecPtr, this.inputBins);
      this.outSpecView = new Float32Array(memory.buffer, outSpecPtr, this.inputBins);
    } else {
      this.inSpecView = null;
      this.outSpecView = null;
    }
    this.hopFill = 0;
    this.dryDelaySamples = this.calculateDryDelaySamples();
    this.dryDelayQueue = new Fifo(Math.max(16384, this.dryDelaySamples + this.hopLength * 4));
    this.resetDryDelay();
  }

  resetStreamingState() {
    this.downsampler.reset();
    this.upsampler.reset();
    this.outputQueue.clear();
    this.inSpecQueue.clear();
    this.outSpecQueue.clear();
    this.resetDryDelay();
    this.outputPrimed = false;
    this.outputLatencySamples = this.calculateOutputLatencySamples();
    this.outputRampSamples = this.calculateOutputRampSamples();
    this.outputRampRemaining = 0;
    this.modelFadeSamples = this.calculateModelFadeSamples();
    this.lastOutputSample = 0;
  }

  calculateDryDelaySamples() {
    const latencyHops = this.exports.denoise_web_algorithmic_latency_hops();
    return Math.max(0, Math.trunc(latencyHops) * this.hopLength);
  }

  resetDryDelay() {
    this.dryDelayQueue.clear();
    for (let i = 0; i < this.dryDelaySamples; i += 1) {
      this.dryDelayQueue.push(0);
    }
  }

  nextDelayedDrySample(sample) {
    if (this.dryDelaySamples <= 0) return sample;
    const delayed = this.dryDelayQueue.shift();
    this.dryDelayQueue.push(sample);
    return delayed;
  }

  calculateOutputLatencySamples() {
    return Math.max(
      RENDER_QUANTUM_SAMPLES * 2,
      Math.ceil(sampleRate * (this.outputLatencyMs / 1000)),
    );
  }

  calculateOutputRampSamples() {
    return Math.max(RENDER_QUANTUM_SAMPLES, Math.ceil(sampleRate * OUTPUT_RAMP_SECONDS));
  }

  calculateModelFadeSamples() {
    return Math.max(this.hopLength, Math.ceil(this.denoiseRate * MODEL_FADE_SECONDS));
  }

  nextModelFadeGain() {
    if (this.modelFadeRemaining <= 0) return 1;
    const gain = 1 - this.modelFadeRemaining / this.modelFadeSamples;
    this.modelFadeRemaining -= 1;
    return Math.max(0, Math.min(1, gain));
  }

  acceptDenoiseSample(sample) {
    if (!this.ready) return;
    this.inputHop[this.hopFill] = sample;
    this.hopFill += 1;
    if (this.hopFill < this.hopLength) return;

    const runDenoise = this.enabled ? 1 : 0;
    const produced = this.exports.denoise_web_process_hop(runDenoise);
    if (produced >= 0) {
      if (produced > 0 && this.inSpecView && this.outSpecView) {
        this.inSpecQueue.pushFloat(this.inSpecView);
        this.outSpecQueue.pushFloat(this.outSpecView);
      }
      const resampleInput = this.resampleInput;
      for (let i = 0; i < this.hopLength; i += 1) {
        const dry = this.nextDelayedDrySample(this.inputHop[i]);
        const processed = produced ? this.outputHop[i] : 0;
        const modelFade = this.nextModelFadeGain();
        resampleInput[i] = this.enabled ? dry + (processed - dry) * modelFade : dry;
      }
      this.upsampler.process(resampleInput);
    }
    this.hopFill = 0;
  }

  nextOutputSample() {
    if (!this.outputPrimed) {
      if (this.outputQueue.length < this.outputLatencySamples) return 0;
      this.outputPrimed = true;
      this.outputRampRemaining = this.outputRampSamples;
    }

    if (this.outputQueue.length <= 0) {
      this.outputPrimed = false;
      this.outputRampRemaining = 0;
      this.lastOutputSample *= 0.98;
      return this.lastOutputSample;
    }

    let value = this.outputQueue.shift();
    if (this.outputRampRemaining > 0) {
      const ramp = 1 - this.outputRampRemaining / this.outputRampSamples;
      value *= ramp;
      this.outputRampRemaining -= 1;
    }
    this.lastOutputSample = value;
    return value;
  }

  process(inputs, outputs) {
    const input = inputs[0]?.[0];
    const output = outputs[0]?.[0];
    if (!output) return true;

    if (!input || !this.ready) {
      output.fill(0);
      return true;
    }

    let inEnergy = 0;
    for (let i = 0; i < input.length; i += 1) {
      const value = input[i];
      inEnergy += value * value;
    }
    this.inputRms = Math.sqrt(inEnergy / input.length);

    this.downsampler.process(input);

    let outEnergy = 0;
    for (let i = 0; i < output.length; i += 1) {
      const value = Math.max(-1, Math.min(1, this.nextOutputSample() * this.gain));
      output[i] = value;
      outEnergy += value * value;
    }
    this.outputRms = Math.sqrt(outEnergy / output.length);
    return true;
  }
}

registerProcessor("denoise-worklet", DenoiseWorklet);
