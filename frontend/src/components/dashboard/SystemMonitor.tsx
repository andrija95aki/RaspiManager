import { useEffect, useRef, useState } from "react";
import { api, wsUrl, type HostInfo, type Stats } from "../../api";
import { bytes, severity, uptime } from "../../format";
import { Sparkline } from "./Sparkline";

const HISTORY = 60; // seconds of sparkline history

export function SystemMonitor({ info }: { info: HostInfo | null }) {
  const [stats, setStats] = useState<Stats | null>(null);
  const [live, setLive] = useState(false);
  const cpuHist = useRef<number[]>([]);
  const memHist = useRef<number[]>([]);
  const tempHist = useRef<number[]>([]);

  useEffect(() => {
    let ws: WebSocket | null = null;
    let pollTimer: number | undefined;
    let closed = false;

    function ingest(s: Stats) {
      cpuHist.current = [...cpuHist.current, s.cpu.percent].slice(-HISTORY);
      memHist.current = [...memHist.current, s.memory.percent].slice(-HISTORY);
      if (s.temperature_c != null)
        tempHist.current = [...tempHist.current, s.temperature_c].slice(-HISTORY);
      setStats(s);
    }

    // Prefer the WebSocket stream; fall back to polling if it drops.
    function startPolling() {
      if (pollTimer) return;
      pollTimer = window.setInterval(() => {
        api.stats().then(ingest).catch(() => {});
      }, 2000);
    }

    try {
      ws = new WebSocket(wsUrl("/api/system/stats/stream"));
      ws.onopen = () => !closed && setLive(true);
      ws.onmessage = (e) => ingest(JSON.parse(e.data));
      ws.onclose = () => {
        if (closed) return;
        setLive(false);
        startPolling();
      };
      ws.onerror = () => ws?.close();
    } catch {
      startPolling();
    }

    return () => {
      closed = true;
      ws?.close();
      if (pollTimer) clearInterval(pollTimer);
    };
  }, []);

  if (!stats) {
    return <div className="hint">Connecting to telemetry…</div>;
  }

  const memSev = severity(stats.memory.percent);
  const diskSev = severity(stats.disk.percent);
  const temp = stats.temperature_c;
  const tempSev = temp == null ? "ok" : temp >= 80 ? "danger" : temp >= 65 ? "warn" : "ok";

  return (
    <>
      <div className="grid metrics">
        {/* CPU */}
        <div className="card metric-card">
          <div className="top">
            <span className="label">CPU</span>
            <span className={`badge ${live ? "" : ""}`}>{stats.cpu.count} cores</span>
          </div>
          <div className="value">
            {stats.cpu.percent}<span className="unit">%</span>
          </div>
          <div className="sub">
            load {stats.cpu.load_avg.join(" / ")} · {stats.cpu.freq_mhz} MHz
          </div>
          <Sparkline data={cpuHist.current} color="#e5275f" />
        </div>

        {/* Memory */}
        <div className="card metric-card">
          <div className="top">
            <span className="label">Memory</span>
          </div>
          <div className="value">
            {stats.memory.percent}<span className="unit">%</span>
          </div>
          <div className="sub">
            {bytes(stats.memory.used)} / {bytes(stats.memory.total)}
          </div>
          <div className={`bar ${memSev}`}><span style={{ width: `${stats.memory.percent}%` }} /></div>
        </div>

        {/* Temperature */}
        <div className="card metric-card">
          <div className="top">
            <span className="label">Temperature</span>
          </div>
          <div className="value">
            {temp == null ? "—" : temp}
            {temp != null && <span className="unit">°C</span>}
          </div>
          <div className="sub">
            {temp == null ? "sensor unavailable" : tempSev === "ok" ? "nominal" : tempSev === "warn" ? "warm" : "throttling risk"}
          </div>
          {temp != null && <Sparkline data={tempHist.current} max={90} color="#f7b955" />}
        </div>

        {/* Disk */}
        <div className="card metric-card">
          <div className="top">
            <span className="label">Disk /</span>
          </div>
          <div className="value">
            {stats.disk.percent}<span className="unit">%</span>
          </div>
          <div className="sub">
            {bytes(stats.disk.free)} free of {bytes(stats.disk.total)}
          </div>
          <div className={`bar ${diskSev}`}><span style={{ width: `${stats.disk.percent}%` }} /></div>
        </div>

        {/* Uptime */}
        <div className="card metric-card">
          <div className="top"><span className="label">Uptime</span></div>
          <div className="value" style={{ fontSize: 24 }}>{uptime(stats.uptime_seconds)}</div>
          <div className="sub">{info?.kernel ? `kernel ${info.kernel}` : ""}</div>
        </div>
      </div>

      {/* Per-core */}
      <div className="section" style={{ marginTop: 22 }}>
        <h3>Per-core load</h3>
        <div className="card panel">
          <div className="cores">
            {stats.cpu.per_core.map((p, i) => (
              <div className="core" key={i}>
                <div className="n">core {i}</div>
                <div className="p" style={{ color: severity(p) === "danger" ? "var(--danger)" : severity(p) === "warn" ? "var(--warn)" : "var(--text)" }}>
                  {p}%
                </div>
                <div className={`bar ${severity(p)}`} style={{ marginTop: 6 }}>
                  <span style={{ width: `${p}%` }} />
                </div>
              </div>
            ))}
          </div>
        </div>
      </div>

      {/* Processes */}
      <div className="section">
        <h3>Top processes · {stats.processes.total} running</h3>
        <div className="card panel" style={{ paddingTop: 8 }}>
          <table className="proc-table">
            <thead>
              <tr>
                <th>PID</th>
                <th>Name</th>
                <th>User</th>
                <th>CPU %</th>
                <th>Mem %</th>
              </tr>
            </thead>
            <tbody>
              {stats.processes.top.map((p) => (
                <tr key={p.pid}>
                  <td className="dim">{p.pid}</td>
                  <td className="name">{p.name}</td>
                  <td className="dim">{p.user}</td>
                  <td>{p.cpu}</td>
                  <td>{p.mem}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      </div>
    </>
  );
}
