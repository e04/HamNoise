import { Box, Container, Flex, Stack, Text } from "@mantine/core";
import { useDenoise } from "./hooks/useDenoise";
import {
  INPUT_SOURCES,
  MAX_OUTPUT_BUFFER_MS,
  MIN_OUTPUT_BUFFER_MS,
  MODEL_OPTIONS,
  OUTPUT_BUFFER_STEP_MS,
} from "./audio/const";
import {
  AudioSelectControl,
  FileSelectControl,
  SliderControl,
  SquareControlButton,
  type SelectOption,
} from "./components/ControlPrimitives";
import { Meters } from "./components/Meters";
import { Scopes } from "./components/Scopes";
import { useScreenWakeLock } from "./hooks/useScreenWakeLock";

const REPO_URL = "https://github.com/e04/HamNoise";
const SOURCE_ORDER = [
  INPUT_SOURCES.microphone,
  INPUT_SOURCES.audioFile,
] as const;
const WET_LEVELS = [
  { label: "OFF", value: 0 },
  { label: "LOW", value: 0.33 },
  { label: "MID", value: 0.66 },
  { label: "HIGH", value: 1 },
] as const;

function deviceOptions(
  devices: readonly MediaDeviceInfo[],
  fallbackLabel: string,
): SelectOption[] {
  return [
    { value: "", label: fallbackLabel },
    ...devices.map((device, index) => ({
      value: device.deviceId,
      label: device.label || `${fallbackLabel} ${index + 1}`,
    })),
  ];
}

// A controlled <select> only stays selected when its value is a known option;
// fall back to the default entry otherwise (e.g. a saved device that is gone).
function resolveValue(options: readonly SelectOption[], value: string): string {
  return options.some((option) => option.value === value) ? value : "";
}

function nextSource(source: (typeof SOURCE_ORDER)[number]) {
  const currentIndex = SOURCE_ORDER.indexOf(source);
  return SOURCE_ORDER[(currentIndex + 1) % SOURCE_ORDER.length];
}

function sourceLabel(source: (typeof SOURCE_ORDER)[number]): string {
  if (source === INPUT_SOURCES.microphone) return "MIC";
  return "FILE";
}

function nextModelId(modelId: (typeof MODEL_OPTIONS)[number]["value"]) {
  const currentIndex = MODEL_OPTIONS.findIndex((option) => option.value === modelId);
  return MODEL_OPTIONS[(currentIndex + 1) % MODEL_OPTIONS.length].value;
}

function closestWetLevelIndex(wet: number): number {
  return WET_LEVELS.reduce((bestIndex, level, index) => {
    const bestDistance = Math.abs(wet - WET_LEVELS[bestIndex].value);
    const distance = Math.abs(wet - level.value);
    return distance < bestDistance ? index : bestIndex;
  }, 0);
}

function nextWet(wet: number): number {
  const currentIndex = closestWetLevelIndex(wet);
  return WET_LEVELS[(currentIndex + 1) % WET_LEVELS.length].value;
}

function App() {
  const denoise = useDenoise();
  const {
    running,
    supported,
    devices,
    inputLevel,
    outputLevel,
    source,
    setSource,
    inputDeviceId,
    setInputDeviceId,
    inputFileName,
    setInputFile,
    outputDeviceId,
    setOutputDeviceId,
    modelId,
    setModelId,
    wet,
    setWet,
    gain,
    setGain,
    outputBufferMs,
    setOutputBufferMs,
    start,
    stop,
  } = denoise;

  const inputOptions = deviceOptions(devices.inputs, "Default input");
  const outputOptions = deviceOptions(devices.outputs, "Default output");
  const isMicrophone = source === INPUT_SOURCES.microphone;
  const isAudioFile = source === INPUT_SOURCES.audioFile;
  const modelLabel = MODEL_OPTIONS.find((option) => option.value === modelId)?.label ?? "CW";
  const wetLabel = WET_LEVELS[closestWetLevelIndex(wet)].label;
  const canStart = supported && (!isAudioFile || Boolean(inputFileName));

  useScreenWakeLock(running);

  return (
    <Container size={800} px={0} py={8}>
      <Stack gap={8}>
        <Box px={8}>
          <a href={REPO_URL} style={{ textDecoration: "none" }}>
            <Text
              size="xl"
              fw={800}
              c="white"
              style={{
                fontFamily: '"Doto", monospace',
                letterSpacing: "0.03em",
              }}
            >
              HamNoise
            </Text>
          </a>
        </Box>

        <Box px={8}>
          <Stack gap={12}>
            <Flex gap="sm" wrap="wrap">
              <SquareControlButton
                title="POWER"
                valueLabel={running ? "ON" : "OFF"}
                onClick={running ? stop : start}
                disabled={!canStart}
                color={running ? "green" : "red"}
                borderStyle={
                  running
                    ? "1px solid var(--mantine-color-green-6)"
                    : "1px solid var(--mantine-color-pink-9)"
                }
              />
              <SquareControlButton
                title="SOURCE"
                valueLabel={sourceLabel(source)}
                onClick={() => setSource(nextSource(source))}
              />
              <SquareControlButton
                title="MODEL"
                valueLabel={modelLabel}
                onClick={() => setModelId(nextModelId(modelId))}
              />
              <SquareControlButton
                title="LEVEL"
                valueLabel={wetLabel}
                onClick={() => setWet(nextWet(wet))}
                color={wetLabel === "OFF" ? undefined : "violet"}
                borderStyle={
                  wetLabel === "OFF"
                    ? undefined
                    : "1px solid var(--mantine-color-violet-6)"
                }
              />
            </Flex>

            <Flex gap="sm" wrap="wrap">
              {isAudioFile ? (
                <FileSelectControl
                  style={{ flex: "1 1 240px" }}
                  label="INPUT"
                  valueLabel={inputFileName || "Choose file"}
                  onChange={(event) => {
                    const file = event.currentTarget.files?.[0] ?? null;
                    if (file) setInputFile(file);
                    event.currentTarget.value = "";
                  }}
                />
              ) : (
                <AudioSelectControl
                  style={{ flex: "1 1 240px" }}
                  label="INPUT"
                  data={inputOptions}
                  value={resolveValue(inputOptions, inputDeviceId)}
                  onChange={(event) => setInputDeviceId(event.currentTarget.value)}
                  disabled={!isMicrophone}
                />
              )}
              <AudioSelectControl
                style={{ flex: "1 1 240px" }}
                label="OUTPUT"
                data={outputOptions}
                value={resolveValue(outputOptions, outputDeviceId)}
                onChange={(event) => setOutputDeviceId(event.currentTarget.value)}
                disabled={!devices.canSelectOutput}
              />
            </Flex>

            <Flex gap="sm" wrap="wrap">
              <SliderControl
                label="OUTPUT GAIN"
                valueLabel={`${gain.toFixed(2)}×`}
                value={gain}
                min={0}
                max={2}
                step={0.01}
                onChange={setGain}
              />
              <SliderControl
                label="BUFFER"
                valueLabel={`${Math.round(outputBufferMs)} ms`}
                value={outputBufferMs}
                min={MIN_OUTPUT_BUFFER_MS}
                max={MAX_OUTPUT_BUFFER_MS}
                step={OUTPUT_BUFFER_STEP_MS}
                onChange={setOutputBufferMs}
              />
            </Flex>
          </Stack>
        </Box>

        <Box px={8}>
          <Meters inputLevel={inputLevel} outputLevel={outputLevel} />
        </Box>

        <Box px={8}>
          <Scopes
            registerInputScope={denoise.registerInputScope}
            registerOutputScope={denoise.registerOutputScope}
          />
        </Box>

        <Box px={8}>
          <Flex justify="right">
            <Text component="a" c="dimmed" href="https://github.com/e04/">
              Copyright © 2026 e04
            </Text>
          </Flex>
        </Box>
      </Stack>
    </Container>
  );
}

export default App;
