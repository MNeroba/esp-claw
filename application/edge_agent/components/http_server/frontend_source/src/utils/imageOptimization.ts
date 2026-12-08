/**
 * Browser-side image preparation for Web Chat.
 *
 * The device has limited PSRAM and a 512 KiB effective image ceiling. Decode
 * and resize in the user's browser; upload only the bounded result. No CDN or
 * image library is used.
 */

export type ImageQuality = 'fast' | 'balanced' | 'high';

export type OptimizedImage = {
  file: File;
  originalName: string;
  originalSize: number;
  originalWidth: number;
  originalHeight: number;
  width: number;
  height: number;
  size: number;
  mime: string;
  optimized: boolean;
};

export class ImageOptimizationError extends Error {
  constructor(public readonly code: 'type' | 'tooLarge' | 'pixels' | 'decode' | 'encode' | 'stillTooLarge') {
    super(code);
  }
}

type Preset = { longSide: number; targetBytes: number };

const PRESETS: Record<ImageQuality, Preset> = {
  fast: { longSide: 640, targetBytes: 128 * 1024 },
  balanced: { longSide: 1024, targetBytes: 256 * 1024 },
  high: { longSide: 1600, targetBytes: 512 * 1024 },
};

const MAX_SOURCE_BYTES = 50 * 1024 * 1024;
const MAX_PIXELS = 60_000_000;
const MIN_LONG_SIDE = 320;
const MAX_ITERATIONS = 5;
const JPEG_QUALITIES = [0.9, 0.82, 0.72, 0.62, 0.52];

function isSupportedImage(file: File): boolean {
  return /^image\/(jpeg|jpg|png|webp|gif)$/i.test(file.type);
}

function isPng(file: File): boolean {
  return file.type === 'image/png';
}

function fileWithName(blob: Blob, name: string, mime: string): File {
  const base = name.replace(/\.[^.]+$/, '') || 'image';
  const ext = mime === 'image/png' ? '.png' : '.jpg';
  return new File([blob], base + ext, { type: mime, lastModified: Date.now() });
}

function blobToFile(blob: Blob, name: string, mime: string): File {
  return fileWithName(blob, name, mime);
}

function makeCanvas(width: number, height: number): {
  canvas: HTMLCanvasElement | OffscreenCanvas;
  ctx: CanvasRenderingContext2D | OffscreenCanvasRenderingContext2D;
} {
  if (typeof OffscreenCanvas !== 'undefined') {
    const canvas = new OffscreenCanvas(width, height);
    const ctx = canvas.getContext('2d');
    if (!ctx) throw new ImageOptimizationError('decode');
    return { canvas, ctx };
  }
  const canvas = document.createElement('canvas');
  canvas.width = width;
  canvas.height = height;
  const ctx = canvas.getContext('2d');
  if (!ctx) throw new ImageOptimizationError('decode');
  return { canvas, ctx };
}

function canvasBlob(
  canvas: HTMLCanvasElement | OffscreenCanvas,
  type: string,
  quality?: number,
): Promise<Blob> {
  if ('convertToBlob' in canvas) {
    return canvas.convertToBlob({ type, quality });
  }
  return new Promise((resolve, reject) => {
    canvas.toBlob(
      (blob) => (blob ? resolve(blob) : reject(new ImageOptimizationError('encode'))),
      type,
      quality,
    );
  });
}

async function decode(file: File): Promise<{ bitmap: ImageBitmap | null; width: number; height: number }> {
  if (typeof createImageBitmap === 'function') {
    try {
      const bitmap = await createImageBitmap(file, { imageOrientation: 'from-image' });
      return { bitmap, width: bitmap.width, height: bitmap.height };
    } catch {
      /* fall back to an HTMLImageElement below */
    }
  }
  const url = URL.createObjectURL(file);
  try {
    const img = new Image();
    img.decoding = 'async';
    await new Promise<void>((resolve, reject) => {
      img.onload = () => resolve();
      img.onerror = () => reject(new ImageOptimizationError('decode'));
      img.src = url;
    });
    return { bitmap: null, width: img.naturalWidth, height: img.naturalHeight };
  } finally {
    URL.revokeObjectURL(url);
  }
}

async function render(
  source: CanvasImageSource,
  width: number,
  height: number,
  mime: 'image/png' | 'image/jpeg',
  quality?: number,
): Promise<Blob> {
  const { canvas, ctx } = makeCanvas(width, height);
  try {
    ctx.drawImage(source, 0, 0, width, height);
    return await canvasBlob(canvas, mime, quality);
  } finally {
    if ('width' in canvas) canvas.width = 0;
    if ('height' in canvas) canvas.height = 0;
  }
}

/** Optimize one file. The caller must process files sequentially so only one
 *  large bitmap/canvas is alive at a time. */
export async function optimizeImage(
  file: File,
  quality: ImageQuality,
  maxBytes: number,
  enabled: boolean,
): Promise<OptimizedImage> {
  if (!isSupportedImage(file)) throw new ImageOptimizationError('type');
  if (file.size > MAX_SOURCE_BYTES) throw new ImageOptimizationError('tooLarge');
  const effectiveLimit = Math.max(1, Math.min(maxBytes, 512 * 1024));
  const preset = PRESETS[quality] ?? PRESETS.balanced;
  const compressionLimit = Math.min(preset.targetBytes, effectiveLimit);

  if (!enabled && file.size > effectiveLimit) throw new ImageOptimizationError('tooLarge');

  let decoded: { bitmap: ImageBitmap | null; width: number; height: number } | null = null;
  let source: CanvasImageSource | null = null;
  try {
    decoded = await decode(file);
    if (decoded.width * decoded.height > MAX_PIXELS) throw new ImageOptimizationError('pixels');
    if (!decoded.width || !decoded.height) throw new ImageOptimizationError('decode');
    const longSide = Math.max(decoded.width, decoded.height);
    if (!enabled || (file.size <= compressionLimit && longSide <= preset.longSide)) {
      return {
        file,
        originalName: file.name,
        originalSize: file.size,
        originalWidth: decoded.width,
        originalHeight: decoded.height,
        width: decoded.width,
        height: decoded.height,
        size: file.size,
        mime: file.type,
        optimized: false,
      };
    }
    source = decoded.bitmap ?? (await (async () => {
      const url = URL.createObjectURL(file);
      try {
        const img = new Image();
        img.decoding = 'async';
        await new Promise<void>((resolve, reject) => {
          img.onload = () => resolve();
          img.onerror = () => reject(new ImageOptimizationError('decode'));
          img.src = url;
        });
        return img;
      } finally {
        URL.revokeObjectURL(url);
      }
    })());

    const baseScale = Math.min(1, preset.longSide / longSide);
    let width = Math.max(1, Math.round(decoded.width * baseScale));
    let height = Math.max(1, Math.round(decoded.height * baseScale));

    /* Keep PNG when the image is already PNG and fits; this preserves
     * screenshots, text edges and transparency better than JPEG. */
    if (isPng(file)) {
      const png = await render(source, width, height, 'image/png');
      if (png.size <= compressionLimit) {
        return {
          file: blobToFile(png, file.name, 'image/png'),
          originalName: file.name,
          originalSize: file.size,
          originalWidth: decoded.width,
          originalHeight: decoded.height,
          width,
          height,
          size: png.size,
          mime: 'image/png',
          optimized: true,
        };
      }
    }

    for (let iteration = 0; iteration < MAX_ITERATIONS; iteration++) {
      if (Math.max(width, height) < MIN_LONG_SIDE) break;
      for (const jpegQuality of JPEG_QUALITIES) {
        const jpeg = await render(source, width, height, 'image/jpeg', jpegQuality);
        if (jpeg.size <= compressionLimit) {
          return {
            file: blobToFile(jpeg, file.name, 'image/jpeg'),
            originalName: file.name,
            originalSize: file.size,
            originalWidth: decoded.width,
            originalHeight: decoded.height,
            width,
            height,
            size: jpeg.size,
            mime: 'image/jpeg',
            optimized: true,
          };
        }
      }
      width = Math.max(1, Math.round(width * 0.8));
      height = Math.max(1, Math.round(height * 0.8));
    }
    throw new ImageOptimizationError('stillTooLarge');
  } finally {
    decoded?.bitmap?.close();
  }
}

/** The original file, when optimization is disabled or unnecessary. */
export function originalImage(file: File): OptimizedImage {
  return {
    file,
    originalName: file.name,
    originalSize: file.size,
    originalWidth: 0,
    originalHeight: 0,
    width: 0,
    height: 0,
    size: file.size,
    mime: file.type,
    optimized: false,
  };
}
