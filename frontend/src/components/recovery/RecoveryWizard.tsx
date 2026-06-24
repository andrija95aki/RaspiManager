import { useEffect, useState } from "react";
import { api, type WifiNetwork } from "../../api";

/**
 * Shown (instead of the dashboard or login) when the device is provisioned but
 * has lost its saved network — the watchdog has raised the fallback AP and the
 * owner is connected to it. The only thing they can do here is point the device
 * at a reachable Wi-Fi network, so this is a deliberately stripped-down,
 * single-purpose screen.
 */
function SignalBars({ signal }: { signal: number }) {
  const level = Math.round((signal / 100) * 4);
  return (
    <span className="signal-bars" title={`${signal}%`}>
      {[1, 2, 3, 4].map((i) => (
        <i
          key={i}
          className={i <= level ? "on" : ""}
          style={{ height: `${4 + i * 3}px` }}
        />
      ))}
    </span>
  );
}

export function RecoveryWizard({ hostname }: { hostname: string | null }) {
  const [networks, setNetworks] = useState<WifiNetwork[]>([]);
  const [scanning, setScanning] = useState(true);
  const [selected, setSelected] = useState<WifiNetwork | null>(null);
  const [password, setPassword] = useState("");
  const [submitted, setSubmitted] = useState<string | null>(null);
  const [error, setError] = useState<string | null>(null);

  async function scan() {
    setScanning(true);
    setError(null);
    try {
      const { networks } = await api.recoveryScanWifi();
      setNetworks(networks);
    } catch {
      setError("Couldn't scan for networks. Try again.");
    } finally {
      setScanning(false);
    }
  }

  useEffect(() => {
    scan();
  }, []);

  const needsPassword = selected ? selected.security.trim() !== "" : false;
  const canConnect = selected && (!needsPassword || password.length > 0);

  async function connect() {
    if (!selected) return;
    setError(null);
    try {
      const res = await api.recoveryConnect(selected.ssid, password);
      setSubmitted(res.message);
    } catch (e) {
      setError(e instanceof Error ? e.message : "Failed to start connection");
    }
  }

  return (
    <div className="center-screen">
      <div className="card wizard-card">
        <div className="brand">
          <div className="dot" />
          <h1>RaspiManager</h1>
        </div>

        {submitted ? (
          <>
            <p className="subtitle">Reconnecting…</p>
            <div className="lan-banner ok" style={{ marginTop: 8 }}>
              <span>📶</span>
              <div>
                <b>Connecting to “{selected?.ssid}”</b>
                <div className="hint">{submitted}</div>
                <div className="hint" style={{ marginTop: 8 }}>
                  Once {hostname ?? "the device"} is back on your network, reopen
                  its dashboard. If the <b>RaspiManager</b> Wi-Fi reappears, the
                  password was wrong — rejoin it and try again.
                </div>
              </div>
            </div>
          </>
        ) : (
          <>
            <p className="subtitle">
              Network lost — reconnect {hostname ?? "your device"}.
            </p>

            <div className="lan-banner" style={{ marginBottom: 16 }}>
              <span>⚠️</span>
              <div>
                <b>Saved Wi-Fi unreachable</b>
                <div className="hint">
                  The device started its own network for setup. Choose a network
                  below to bring it back online.
                </div>
              </div>
            </div>

            <div
              style={{
                display: "flex",
                justifyContent: "space-between",
                alignItems: "center",
                marginBottom: 10,
              }}
            >
              <label style={{ margin: 0 }}>Available Wi-Fi networks</label>
              <button className="ghost copy-btn" onClick={scan} disabled={scanning}>
                {scanning ? "Scanning…" : "↻ Rescan"}
              </button>
            </div>

            <div className="wifi-list">
              {networks.length === 0 && !scanning && (
                <div className="hint" style={{ padding: 12 }}>
                  No networks found.
                </div>
              )}
              {networks.map((n) => (
                <div
                  key={n.ssid}
                  className={`wifi-row ${selected?.ssid === n.ssid ? "selected" : ""}`}
                  onClick={() => {
                    setSelected(n);
                    setPassword("");
                  }}
                >
                  <SignalBars signal={n.signal} />
                  <span className="ssid">{n.ssid}</span>
                  {n.security && <span className="lock">🔒 {n.security}</span>}
                </div>
              ))}
            </div>

            {selected && needsPassword && (
              <div className="field" style={{ marginTop: 16 }}>
                <label>Password for “{selected.ssid}”</label>
                <input
                  type="password"
                  value={password}
                  autoFocus
                  onChange={(e) => setPassword(e.target.value)}
                  placeholder="Network password"
                />
              </div>
            )}

            {error && <div className="error-text">{error}</div>}

            <div className="wizard-actions">
              <button className="primary grow" disabled={!canConnect} onClick={connect}>
                Connect →
              </button>
            </div>
          </>
        )}
      </div>
    </div>
  );
}
