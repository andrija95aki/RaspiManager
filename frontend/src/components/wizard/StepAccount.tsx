import { useState } from "react";

export interface Account {
  username: string;
  password: string;
}

interface Props {
  initial: Account | null;
  submitting: boolean;
  error: string | null;
  onBack: () => void;
  onSubmit: (account: Account) => void;
}

const USERNAME_RE = /^[a-z][a-z0-9_-]{0,31}$/;

export function StepAccount({ initial, submitting, error, onBack, onSubmit }: Props) {
  const [username, setUsername] = useState(initial?.username ?? "");
  const [password, setPassword] = useState(initial?.password ?? "");
  const [confirm, setConfirm] = useState(initial?.password ?? "");
  const [localError, setLocalError] = useState<string | null>(null);

  function submit() {
    if (!USERNAME_RE.test(username)) {
      setLocalError(
        "Username must start with a lowercase letter and use only lowercase letters, digits, '-' or '_'."
      );
      return;
    }
    if (password.length < 8) {
      setLocalError("Password must be at least 8 characters.");
      return;
    }
    if (password !== confirm) {
      setLocalError("Passwords do not match.");
      return;
    }
    setLocalError(null);
    onSubmit({ username, password });
  }

  return (
    <div>
      <h2 className="step-title">Create your account</h2>
      <p className="step-desc">
        This becomes your dashboard login and a Linux user with sudo access. Your
        device hostname will be{" "}
        <b>raspi-{username || "username"}</b>.
      </p>

      <div className="field">
        <label>Username</label>
        <input
          value={username}
          autoFocus
          autoCapitalize="none"
          autoCorrect="off"
          spellCheck={false}
          onChange={(e) => setUsername(e.target.value.toLowerCase())}
          placeholder="e.g. andrija"
        />
      </div>
      <div className="field">
        <label>Password</label>
        <input
          type="password"
          value={password}
          onChange={(e) => setPassword(e.target.value)}
          placeholder="At least 8 characters"
        />
      </div>
      <div className="field">
        <label>Confirm password</label>
        <input
          type="password"
          value={confirm}
          onChange={(e) => setConfirm(e.target.value)}
          onKeyDown={(e) => e.key === "Enter" && submit()}
          placeholder="Repeat password"
        />
      </div>

      {(localError || error) && <div className="error-text">{localError || error}</div>}

      <div className="wizard-actions">
        <button className="ghost" onClick={onBack} disabled={submitting}>
          ← Back
        </button>
        <button className="primary grow" onClick={submit} disabled={submitting}>
          {submitting ? "Configuring…" : "Create & finish →"}
        </button>
      </div>
    </div>
  );
}
