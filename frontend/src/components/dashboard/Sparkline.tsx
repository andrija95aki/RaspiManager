import { useEffect, useRef } from "react";

interface Props {
  data: number[];   // values 0..max
  max?: number;     // defaults to 100 (percentages)
  color?: string;
  height?: number;
}

// Lightweight dependency-free sparkline drawn on a canvas (works fully offline).
export function Sparkline({ data, max = 100, color = "#e5275f", height = 46 }: Props) {
  const ref = useRef<HTMLCanvasElement>(null);

  useEffect(() => {
    const canvas = ref.current;
    if (!canvas) return;
    const dpr = window.devicePixelRatio || 1;
    const w = canvas.clientWidth;
    const h = height;
    canvas.width = w * dpr;
    canvas.height = h * dpr;
    const ctx = canvas.getContext("2d");
    if (!ctx) return;
    ctx.scale(dpr, dpr);
    ctx.clearRect(0, 0, w, h);
    if (data.length < 2) return;

    const pad = 2;
    const stepX = (w - pad * 2) / (data.length - 1);
    const y = (v: number) => h - pad - (Math.min(v, max) / max) * (h - pad * 2);
    const x = (i: number) => pad + i * stepX;

    // area fill
    const grad = ctx.createLinearGradient(0, 0, 0, h);
    grad.addColorStop(0, color + "55");
    grad.addColorStop(1, color + "00");
    ctx.beginPath();
    ctx.moveTo(x(0), y(data[0]));
    data.forEach((v, i) => ctx.lineTo(x(i), y(v)));
    ctx.lineTo(x(data.length - 1), h);
    ctx.lineTo(x(0), h);
    ctx.closePath();
    ctx.fillStyle = grad;
    ctx.fill();

    // line
    ctx.beginPath();
    ctx.moveTo(x(0), y(data[0]));
    data.forEach((v, i) => ctx.lineTo(x(i), y(v)));
    ctx.strokeStyle = color;
    ctx.lineWidth = 2;
    ctx.lineJoin = "round";
    ctx.stroke();
  }, [data, max, color, height]);

  return <canvas ref={ref} className="spark" style={{ height }} />;
}
