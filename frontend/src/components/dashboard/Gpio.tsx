import { useEffect, useState } from "react";
import { api, type GpioPin } from "../../api";

export function Gpio() {
  const [pins, setPins] = useState<GpioPin[]>([]);
  const [backend, setBackend] = useState<string>("");
  const [busy, setBusy] = useState<number | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [loading, setLoading] = useState(true);

  async function load() {
    try {
      const r = await api.gpio();
      setPins(r.pins);
      setBackend(r.backend);
    } catch (e) {
      setError(e instanceof Error ? e.message : "Failed to load GPIO");
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => {
    load();
    // Poll inputs so external changes show up.
    const t = setInterval(load, 4000);
    return () => clearInterval(t);
  }, []);

  async function run(bcm: number, fn: () => Promise<{ pins: GpioPin[] }>) {
    setBusy(bcm);
    setError(null);
    try {
      const r = await fn();
      setPins(r.pins);
    } catch (e) {
      setError(e instanceof Error ? e.message : "GPIO command failed");
    } finally {
      setBusy(null);
    }
  }

  if (loading) return <div className="hint">Reading GPIO header…</div>;

  return (
    <>
      <div className="toolbar">
        <span className="meta">
          40-pin header · backend:{" "}
          <span className={`badge ${backend === "mock" ? "dev" : ""}`}>{backend}</span>
        </span>
        {backend === "mock" && (
          <span className="hint">virtual pins (no Pi hardware detected)</span>
        )}
        <button className="ghost" onClick={load} style={{ marginLeft: "auto" }}>↻ Refresh</button>
      </div>
      {error && <div className="error-text" style={{ marginBottom: 12 }}>{error}</div>}

      <div className="gpio-grid">
        {pins.map((p) => {
          const out = p.mode === "output";
          const high = p.value === 1;
          return (
            <div className={`gpio-pin card ${high ? "high" : ""}`} key={p.bcm}>
              <div className="gpio-head">
                <div>
                  <div className="gpio-name">{p.name}</div>
                  <div className="gpio-sub">pin {p.physical}{p.function ? ` · ${p.function}` : ""}</div>
                </div>
                <span className={`led ${high ? "on" : ""}`} />
              </div>

              <div className="gpio-controls">
                <select
                  value={p.mode}
                  disabled={busy === p.bcm}
                  onChange={(e) => run(p.bcm, () => api.gpioConfigure(p.bcm, e.target.value, p.pull))}
                >
                  <option value="input">input</option>
                  <option value="output">output</option>
                </select>

                {!out && (
                  <select
                    value={p.pull}
                    disabled={busy === p.bcm}
                    onChange={(e) => run(p.bcm, () => api.gpioConfigure(p.bcm, "input", e.target.value))}
                    title="pull resistor"
                  >
                    <option value="off">pull off</option>
                    <option value="up">pull up</option>
                    <option value="down">pull down</option>
                  </select>
                )}

                {out ? (
                  <button
                    className={`toggle ${high ? "on" : ""}`}
                    disabled={busy === p.bcm}
                    onClick={() => run(p.bcm, () => api.gpioWrite(p.bcm, high ? 0 : 1))}
                  >
                    {high ? "HIGH" : "LOW"}
                  </button>
                ) : (
                  <span className={`read ${high ? "on" : ""}`}>{high ? "1" : "0"}</span>
                )}
              </div>
            </div>
          );
        })}
      </div>
    </>
  );
}
