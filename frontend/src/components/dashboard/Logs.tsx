import { useEffect, useRef, useState } from "react";
import { api, wsUrl, type LogEntry, type Service } from "../../api";

const MAX_LINES = 1000;

function ts(time: number | null): string {
  if (!time) return "";
  const d = new Date(time * 1000);
  return d.toLocaleTimeString([], { hour12: false }) + "." +
    String(d.getMilliseconds()).padStart(3, "0");
}

export function Logs() {
  const [entries, setEntries] = useState<LogEntry[]>([]);
  const [units, setUnits] = useState<string[]>([]);
  const [unit, setUnit] = useState<string>("");
  const [following, setFollowing] = useState(true);
  const [autoscroll, setAutoscroll] = useState(true);
  const boxRef = useRef<HTMLDivElement>(null);
  const wsRef = useRef<WebSocket | null>(null);

  // Populate the unit filter from the services list.
  useEffect(() => {
    api.services().then(({ services }) => {
      setUnits(services.map((s: Service) => s.unit).sort());
    }).catch(() => {});
  }, []);

  // (Re)load the backlog + (re)open the follow stream when unit/following change.
  useEffect(() => {
    let alive = true;
    setEntries([]);
    api.logs(unit || null, 200).then((r) => alive && setEntries(r.entries)).catch(() => {});

    wsRef.current?.close();
    if (!following) return;

    const qs = unit ? `?unit=${encodeURIComponent(unit)}` : "";
    const ws = new WebSocket(wsUrl(`/api/system/logs/stream${qs}`));
    wsRef.current = ws;
    ws.onmessage = (e) => {
      const entry: LogEntry = JSON.parse(e.data);
      setEntries((prev) => [...prev, entry].slice(-MAX_LINES));
    };
    return () => {
      alive = false;
      ws.close();
    };
  }, [unit, following]);

  // Keep pinned to the bottom while autoscroll is on.
  useEffect(() => {
    if (autoscroll && boxRef.current) {
      boxRef.current.scrollTop = boxRef.current.scrollHeight;
    }
  }, [entries, autoscroll]);

  return (
    <>
      <div className="toolbar">
        <select value={unit} onChange={(e) => setUnit(e.target.value)} className="search">
          <option value="">All units</option>
          {units.map((u) => (
            <option key={u} value={u}>{u}</option>
          ))}
        </select>
        <button
          className={following ? "primary" : "ghost"}
          onClick={() => setFollowing((f) => !f)}
        >
          {following ? "● Following" : "▷ Follow"}
        </button>
        <label className="check">
          <input type="checkbox" checked={autoscroll} onChange={(e) => setAutoscroll(e.target.checked)} />
          Autoscroll
        </label>
        <button className="ghost" onClick={() => setEntries([])}>Clear</button>
      </div>

      <div className="log-box card" ref={boxRef}>
        {entries.length === 0 && <div className="hint" style={{ padding: 12 }}>No log entries.</div>}
        {entries.map((e, i) => (
          <div className={`log-line prio-${e.priority}`} key={i}>
            <span className="log-time">{ts(e.time)}</span>
            <span className={`log-prio prio-${e.priority}`}>{e.priority}</span>
            <span className="log-unit">{e.unit.replace(/\.service$/, "")}</span>
            <span className="log-msg">{e.message}</span>
          </div>
        ))}
      </div>
    </>
  );
}
