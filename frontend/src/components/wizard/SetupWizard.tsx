import { useState } from "react";
import { api } from "../../api";
import { StepNetwork, type NetworkChoice } from "./StepNetwork";
import { StepAccount, type Account } from "./StepAccount";
import { StepProvision } from "./StepProvision";

interface Props {
  onComplete: () => void;
}

type Step = 0 | 1 | 2;

export function SetupWizard({ onComplete }: Props) {
  const [step, setStep] = useState<Step>(0);
  const [network, setNetwork] = useState<NetworkChoice | null>(null);
  const [account, setAccount] = useState<Account | null>(null);
  const [submitting, setSubmitting] = useState(false);
  const [error, setError] = useState<string | null>(null);

  async function finish(acct: Account) {
    if (!network) return;
    setAccount(acct);
    setSubmitting(true);
    setError(null);
    try {
      await api.provision({
        username: acct.username,
        password: acct.password,
        network_mode: network.mode,
        wifi_ssid: network.ssid,
        wifi_password: network.password,
      });
      setStep(2);
    } catch (e) {
      setError(e instanceof Error ? e.message : "Provisioning failed");
    } finally {
      setSubmitting(false);
    }
  }

  return (
    <div className="center-screen">
      <div className="card wizard-card">
        <div className="brand">
          <div className="dot" />
          <h1>RaspiManager</h1>
        </div>
        <p className="subtitle">Let’s get your Raspberry Pi online and secured.</p>

        <div className="stepper">
          {[0, 1, 2].map((i) => (
            <div
              key={i}
              className={`pip ${i < step ? "done" : ""} ${i === step ? "active" : ""}`}
            />
          ))}
        </div>

        {step === 0 && (
          <StepNetwork
            onNext={(choice) => {
              setNetwork(choice);
              setStep(1);
            }}
          />
        )}

        {step === 1 && (
          <StepAccount
            initial={account}
            submitting={submitting}
            error={error}
            onBack={() => setStep(0)}
            onSubmit={finish}
          />
        )}

        {step === 2 && (
          <StepProvision
            account={account!}
            network={network!}
            onDone={onComplete}
          />
        )}
      </div>
    </div>
  );
}
