import { useEffect, useMemo, useState } from "react";
import { api, type Service } from "../../api";

const ACTIONS = ["start", "stop", "restart", "enable", "disable"] as const;

function StatusDot({ active }: { active: string }) {
  const on = active === "active";
  const failed = active === "failed";
  const color = failed ? "var(--danger)" : on ? "var(--ok)" : "var(--text-faint)";
  return <span className="status-dot" style={{ background: color }} title={active} />;
}

export function Services() {
  const [services, setServices] = useState<Service[]>([]);
  const [filter, setFilter] = useState("");
  const [busy, setBusy] = useState<string | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [loading, setLoading] = useState(true);

  async function refresh() {
    try {
      const { services } = await api.services();
      setServices(services);
    } catch (e) {
      setError(e instanceof Error ? e.message : "Failed to load services");
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => {
    refresh();
  }, []);

  async function act(unit: string, action: string) {
    setBusy(`${unit}:${action}`);
    setError(null);
    try {
      await api.serviceAction(unit, action);
      await refresh();
    } catch (e) {
      setError(e instanceof Error ? e.message : "Action failed");
    } finally {
      setBusy(null);
    }
  }

  const shown = useMemo(() => {
    const q = filter.toLowerCase();
    return services.filter(
      (s) => s.unit.toLowerCase().includes(q) || s.description.toLowerCase().includes(q)
    );
  }, [services, filter]);

  if (loading) return <div className="hint">Loading services…</div>;

  return (
    <>
      <div className="toolbar">
        <input
          className="search"
          placeholder="Filter services…"
          value={filter}
          onChange={(e) => setFilter(e.target.value)}
        />
        <button className="ghost" onClick={refresh}>↻ Refresh</button>
      </div>
      {error && <div className="error-text" style={{ marginBottom: 12 }}>{error}</div>}

      <div className="card panel" style={{ paddingTop: 8, overflowX: "auto" }}>
        <table className="proc-table svc-table">
          <thead>
            <tr>
              <th></th>
              <th>Unit</th>
              <th>Description</th>
              <th>State</th>
              <th>Boot</th>
              <th style={{ textAlign: "right" }}>Actions</th>
            </tr>
          </thead>
          <tbody>
            {shown.map((s) => (
              <tr key={s.unit}>
                <td><StatusDot active={s.active} /></td>
                <td className="name">{s.unit.replace(/\.service$/, "")}</td>
                <td className="dim">{s.description}</td>
                <td>
                  <span className={`chip ${s.active === "active" ? "ok" : s.active === "failed" ? "danger" : ""}`}>
                    {s.active}/{s.sub}
                  </span>
                </td>
                <td className="dim">{s.enabled}</td>
                <td>
                  <div className="svc-actions">
                    {ACTIONS.map((a) => (
                      <button
                        key={a}
                        className="mini"
                        disabled={busy !== null}
                        onClick={() => act(s.unit, a)}
                      >
                        {busy === `${s.unit}:${a}` ? "…" : a}
                      </button>
                    ))}
                  </div>
                </td>
              </tr>
            ))}
            {shown.length === 0 && (
              <tr><td colSpan={6} className="dim" style={{ padding: 16 }}>No matching services.</td></tr>
            )}
          </tbody>
        </table>
      </div>
    </>
  );
}
