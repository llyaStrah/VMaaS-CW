import { createContext, useCallback, useContext, useEffect, useMemo, useState } from 'react';
import type { ReactNode } from 'react';
import { api, tokens } from './api';
import type { User } from './types';

interface AuthState {
  user: User | null;
  loading: boolean;
  login: (email: string, password: string) => Promise<void>;
  register: (email: string, password: string, displayName: string) => Promise<void>;
  logout: () => Promise<void>;
}

const AuthContext = createContext<AuthState | undefined>(undefined);

export function AuthProvider({ children }: { children: ReactNode }) {
  const [user, setUser] = useState<User | null>(null);
  const [loading, setLoading] = useState(true);

  useEffect(() => {
    let cancelled = false;
    const bootstrap = async () => {
      if (!tokens.access() && !tokens.refresh()) {
        setLoading(false);
        return;
      }
      try {
        const response = await api.me();
        if (!cancelled) setUser(response.user);
      } catch {
        tokens.clear();
      } finally {
        if (!cancelled) setLoading(false);
      }
    };
    void bootstrap();
    return () => {
      cancelled = true;
    };
  }, []);

  const login = useCallback(async (email: string, password: string) => {
    const session = await api.login(email, password);
    tokens.save(session);
    setUser(session.user ?? (await api.me()).user);
  }, []);

  const register = useCallback(async (email: string, password: string, displayName: string) => {
    const session = await api.register(email, password, displayName);
    tokens.save(session);
    setUser(session.user ?? (await api.me()).user);
  }, []);

  const logout = useCallback(async () => {
    try {
      await api.logout();
    } catch {
      // A stale refresh token must not block signing out locally.
    }
    tokens.clear();
    setUser(null);
  }, []);

  const value = useMemo<AuthState>(
    () => ({ user, loading, login, register, logout }),
    [user, loading, login, register, logout],
  );

  return <AuthContext.Provider value={value}>{children}</AuthContext.Provider>;
}

export function useAuth(): AuthState {
  const context = useContext(AuthContext);
  if (!context) throw new Error('useAuth must be used inside AuthProvider');
  return context;
}
