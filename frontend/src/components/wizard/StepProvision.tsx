import { useEffect, useState } from "react";
import type { Account } from "./StepAccount";
import type { NetworkChoice } from "./StepNetwork";

interface Props {
  account: Account;
  network: NetworkChoice;
  onDone: () => void;
}

// The backend has already provisioned by the time we reach this step; this is
// the success / "what happens next" screen. We poll until the dashboard is
// reachable on the new network, then hand off.
export function StepProvision({ account, network, onDone }: Props) {
  const [countdown, setCountdown] = useState(6);

  useEffect(() => {
    const t = setInterval(() => setCountdown((c) => c - 1), 1000);
    return () => clearInterval(t);
  }, []);

  useEffect(() => {
    if (countdown <= 0) onDone();
  }, [countdown, onDone]);

  const target =
    network.mode === "wifi"
      ? `Wi-Fi “${network.ssid}”`
      : "the Ethernet network";

  return (
    <div style={{ textAlign: "center", padding: "8px 4px" }}>
      <div
        className="logo-mark"
        style={{ margin: "6px auto 18px", animation: "none", background: "linear-gradient(140deg,var(--ok),#6ee7c2)" }}
      />
      <h2 className="step-title" style={{ textAlign: "center" }}>You’re all set!</h2>
      <p className="step-desc" style={{ textAlign: "center" }}>
        <b>raspi-{account.username}</b> is configured and joining {target}.
      </p>

      <div className="card" style={{ textAlign: "left", padding: 16, margin: "18px 0" }}>
        <div className="kv"><span className="k">Hostname</span><span className="v">raspi-{account.username}</span></div>
        <div className="kv"><span className="k">User</span><span className="v">{account.username} (sudo)</span></div>
        <div className="kv"><span className="k">Network</span><span className="v">{network.mode === "wifi" ? network.ssid : "Ethernet"}</span></div>
      </div>

      <p className="hint">
        The setup Wi-Fi will switch off. Reconnect your laptop to your normal
        network, then open <b>http://raspi-{account.username}.local</b>.
      </p>

      <div className="wizard-actions">
        <button className="primary grow" onClick={onDone}>
          Go to dashboard {countdown > 0 ? `(${countdown})` : ""}
        </button>
      </div>
    </div>
  );
}
