import { useState } from 'react';
import { useAuth } from '../auth';

export function Login() {
  const { login, register } = useAuth();
  const [mode, setMode] = useState<'login' | 'register'>('login');
  const [email, setEmail] = useState('demo@example.local');
  const [password, setPassword] = useState('Demo1234!');
  const [displayName, setDisplayName] = useState('');
  const [message, setMessage] = useState('');
  const [busy, setBusy] = useState(false);

  const registering = mode === 'register';

  const submit = async (event: React.FormEvent) => {
    event.preventDefault();
    setBusy(true);
    setMessage('');
    try {
      if (registering) await register(email.trim(), password, displayName.trim());
      else await login(email.trim(), password);
    } catch (error) {
      setMessage(error instanceof Error ? error.message : 'Не удалось выполнить вход');
    } finally {
      setBusy(false);
    }
  };

  return (
    <div className="auth-screen">
      <form className="auth-card" onSubmit={submit}>
        <div className="brand auth-brand">
          <span className="brand-mark">V</span>
          <span>
            cloud<span className="brand-light">desk</span>
            <small>VMaaS CONTROL PANEL</small>
          </span>
        </div>
        <div className="eyebrow">{registering ? 'НОВЫЙ АККАУНТ' : 'ДОБРО ПОЖАЛОВАТЬ'}</div>
        <h1>{registering ? 'Создать аккаунт' : 'Войдите в VMaaS'}</h1>
        <p>
          {registering
            ? 'Для аккаунта будет создан личный проект с демонстрационной квотой.'
            : 'Войдите, чтобы управлять проектами и виртуальными машинами.'}
        </p>
        {registering && (
          <label>
            Имя
            <input
              value={displayName}
              onChange={(event) => setDisplayName(event.target.value)}
              maxLength={120}
              required
              autoComplete="name"
              placeholder="Ваше имя"
            />
          </label>
        )}
        <label>
          Email
          <input
            type="email"
            value={email}
            onChange={(event) => setEmail(event.target.value)}
            autoComplete="username"
            required
            maxLength={254}
          />
        </label>
        <label>
          Пароль
          <input
            type="password"
            value={password}
            onChange={(event) => setPassword(event.target.value)}
            autoComplete={registering ? 'new-password' : 'current-password'}
            required
            minLength={8}
            maxLength={128}
          />
        </label>
        {message && <div className="auth-message">{message}</div>}
        <button className="button primary auth-submit" type="submit" disabled={busy}>
          {registering ? 'Зарегистрироваться' : 'Войти'} <span>→</span>
        </button>
        <button
          className="auth-toggle"
          type="button"
          onClick={() => {
            setMode(registering ? 'login' : 'register');
            setMessage('');
          }}
        >
          {registering ? 'Уже есть аккаунт? Войти' : 'Создать аккаунт'}
        </button>
        {!registering && <div className="demo-hint">Демо-доступ: demo@example.local / Demo1234!</div>}
      </form>
    </div>
  );
}
