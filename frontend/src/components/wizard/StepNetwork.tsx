import { useEffect, useState } from "react";
import { api, type LanStatus, type WifiNetwork } from "../../api";

export interface NetworkChoice {
  mode: "lan" | "wifi";
  ssid?: string;
  password?: string;
}

interface Props {
  onNext: (choice: NetworkChoice) => void;
}

function SignalBars({ signal }: { signal: number }) {
  const level = Math.round((signal / 100) * 4); // 0..4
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

export function StepNetwork({ onNext }: Props) {
  const [lan, setLan] = useState<LanStatus | null>(null);
  const [networks, setNetworks] = useState<WifiNetwork[]>([]);
  const [scanning, setScanning] = useState(true);
  const [selected, setSelected] = useState<WifiNetwork | null>(null);
  const [password, setPassword] = useState("");

  async function scan() {
    setScanning(true);
    try {
      const { networks } = await api.scanWifi();
      setNetworks(networks);
    } finally {
      setScanning(false);
    }
  }

  useEffect(() => {
    api.lan().then(setLan).catch(() => setLan(null));
    scan();
  }, []);

  const needsPassword = selected ? selected.security.trim() !== "" : false;
  const canContinueWifi = selected && (!needsPassword || password.length > 0);

  return (
    <div>
      <h2 className="step-title">Connect to a network</h2>
      <p className="step-desc">
        Choose how your Raspberry Pi reaches the internet.
      </p>

      {lan?.ethernet_connected && lan.internet && (
        <div className="lan-banner ok">
          <span>🔌</span>
          <div>
            <b>Ethernet connected</b>
            <div className="hint">
              Internet is available over the LAN cable. You can continue without
              Wi-Fi.
            </div>
            <button
              className="primary"
              style={{ marginTop: 12 }}
              onClick={() => onNext({ mode: "lan" })}
            >
              Continue with Ethernet →
            </button>
          </div>
        </div>
      )}

      <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", marginBottom: 10 }}>
        <label style={{ margin: 0 }}>Available Wi-Fi networks</label>
        <button className="ghost copy-btn" onClick={scan} disabled={scanning}>
          {scanning ? "Scanning…" : "↻ Rescan"}
        </button>
      </div>

      <div className="wifi-list">
        {networks.length === 0 && !scanning && (
          <div className="hint" style={{ padding: 12 }}>No networks found.</div>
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

      <div className="wizard-actions">
        <button
          className="primary grow"
          disabled={!canContinueWifi}
          onClick={() =>
            selected &&
            onNext({ mode: "wifi", ssid: selected.ssid, password })
          }
        >
          Continue →
        </button>
      </div>
    </div>
  );
}
