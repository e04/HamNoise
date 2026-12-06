// Ultra-lightweight scrolling waterfall spectrogram driven directly by the
// STFT magnitude frames already computed inside the WASM engine (no main-thread
// DFT, no per-pixel fillRect calls, no RGB string allocations).
export class WaterfallScope {
  private readonly canvas: HTMLCanvasElement;
  private readonly ctx: CanvasRenderingContext2D;
  private readonly imageData: ImageData;
  private readonly pixels32: Uint32Array;
  private readonly palette32: Uint32Array;
  private binMap: Int16Array = new Int16Array(0);
  private lastBins = 0;

  constructor(canvas: HTMLCanvasElement) {
    this.canvas = canvas;
    const ctx = canvas.getContext("2d", { alpha: false });
    if (!ctx) throw new Error("2d canvas context unavailable");
    this.ctx = ctx;

    this.imageData = ctx.createImageData(canvas.width, canvas.height);
    this.pixels32 = new Uint32Array(this.imageData.data.buffer);
    this.palette32 = WaterfallScope.buildPalette();
    this.clear();
  }

  private static buildPalette(): Uint32Array {
    const stops = [
      [5, 7, 10],
      [18, 42, 84],
      [20, 132, 150],
      [232, 128, 42],
      [255, 246, 191],
    ];
    const bytes = new Uint8Array(256 * 4);
    for (let i = 0; i < 256; i += 1) {
      const v = i / 255;
      const scaled = v * (stops.length - 1);
      const index = Math.min(stops.length - 2, Math.floor(scaled));
      const mix = scaled - index;
      const a = stops[index];
      const b = stops[index + 1];
      const base = i * 4;
      bytes[base + 0] = Math.round(a[0] + (b[0] - a[0]) * mix);
      bytes[base + 1] = Math.round(a[1] + (b[1] - a[1]) * mix);
      bytes[base + 2] = Math.round(a[2] + (b[2] - a[2]) * mix);
      bytes[base + 3] = 255;
    }
    return new Uint32Array(bytes.buffer);
  }

  private ensureBinMap(bins: number): void {
    if (this.lastBins === bins && this.binMap.length === this.canvas.height) return;
    const height = this.canvas.height;
    const map = new Int16Array(height);
    const denom = Math.max(1, height - 1);
    const maxBin = Math.max(0, bins - 1);
    for (let y = 0; y < height; y += 1) {
      const frequencyPosition = 1 - y / denom;
      map[y] = Math.floor(frequencyPosition * maxBin);
    }
    this.binMap = map;
    this.lastBins = bins;
  }

  clear(): void {
    this.pixels32.fill(this.palette32[0]);
    this.ctx.putImageData(this.imageData, 0, 0);
  }

  appendSpectrumFrames(frames: Uint8Array | undefined, bins: number): void {
    if (!frames?.length || bins <= 0) return;
    const frameCount = Math.floor(frames.length / bins);
    if (frameCount <= 0) return;

    this.ensureBinMap(bins);

    const width = this.canvas.width;
    const height = this.canvas.height;
    const pixels = this.pixels32;
    const palette = this.palette32;
    const binMap = this.binMap;

    const shift = Math.min(frameCount, width);
    const startFrame = frameCount - shift;
    const keepCols = width - shift;

    for (let y = 0; y < height; y += 1) {
      const rowStart = y * width;
      if (keepCols > 0) {
        pixels.copyWithin(rowStart, rowStart + shift, rowStart + width);
      }
      const bin = binMap[y];
      const dstBase = rowStart + keepCols;
      for (let f = 0; f < shift; f += 1) {
        const level = frames[(startFrame + f) * bins + bin];
        pixels[dstBase + f] = palette[level];
      }
    }

    this.ctx.putImageData(this.imageData, 0, 0);
  }
}
