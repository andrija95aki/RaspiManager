import { useCallback, useEffect, useState } from "react";
import { api, ApiError, type DeviceState } from "./api";
import { SetupWizard } from "./components/wizard/SetupWizard";
import { Dashboard } from "./components/dashboard/Dashboard";
import { Login } from "./components/dashboard/Login";
import { RecoveryWizard } from "./components/recovery/RecoveryWizard";

type Phase = "loading" | "wizard" | "recovery" | "login" | "dashboard";

export function App() {
  const [phase, setPhase] = useState<Phase>("loading");
  const [state, setState] = useState<DeviceState | null>(null);

  const resolve = useCallback(async () => {
    const st = await api.state();
    setState(st);
    if (!st.provisioned) {
      setPhase("wizard");
      return;
    }
    // Provisioned but the saved network is gone: the device is only reachable
    // via its fallback AP, so force the reconnect wizard — no dashboard/login.
    if (st.recovery_mode) {
      setPhase("recovery");
      return;
    }
    // Provisioned: check whether we already have a valid session.
    try {
      await api.me();
      setPhase("dashboard");
    } catch (e) {
      setPhase(e instanceof ApiError && e.status === 401 ? "login" : "login");
    }
  }, []);

  useEffect(() => {
    resolve().catch(() => setPhase("login"));
  }, [resolve]);

  if (phase === "loading") {
    return (
      <div className="splash">
        <div className="logo-mark" />
        <p>Starting RaspiManager…</p>
      </div>
    );
  }

  if (phase === "wizard") {
    return <SetupWizard onComplete={resolve} />;
  }

  if (phase === "recovery") {
    return <RecoveryWizard hostname={state?.hostname ?? null} />;
  }

  if (phase === "login") {
    return (
      <Login
        hostname={state?.hostname ?? "raspberry pi"}
        onSuccess={() => setPhase("dashboard")}
      />
    );
  }

  return <Dashboard onLogout={() => setPhase("login")} />;
}
