export const ASSET_VERSION = "sr-9600-split-cw-voice-wasm";
export const DISPLAY_MAX_FREQUENCY = 4800;
export const DEFAULT_OUTPUT_BUFFER_MS = 90;
export const MIN_OUTPUT_BUFFER_MS = 15;
export const MAX_OUTPUT_BUFFER_MS = 120;
export const OUTPUT_BUFFER_STEP_MS = 15;

export const INPUT_SOURCES = {
  microphone: "microphone",
  audioFile: "audio-file",
} as const;

export type InputSource = (typeof INPUT_SOURCES)[keyof typeof INPUT_SOURCES];

export const MODEL_OPTIONS = [
  { value: 0, label: "CW" },
  { value: 2, label: "Voice" },
] as const;

export type ModelId = (typeof MODEL_OPTIONS)[number]["value"];

export const dbFromRms = (rms: number): number => {
  if (!Number.isFinite(rms) || rms <= 0.000001) return -Infinity;
  return 20 * Math.log10(rms);
};

// Map a level in dB to a 0-100 meter fill, matching the original web UI.
export const meterWidth = (db: number): number => {
  if (!Number.isFinite(db)) return 0;
  return Math.max(0, Math.min(100, ((db + 60) / 60) * 100));
};
