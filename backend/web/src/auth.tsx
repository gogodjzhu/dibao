import { createContext, useContext, useEffect, useMemo, useState } from 'react';
import type { ReactNode } from 'react';
import { Navigate, useLocation } from 'react-router-dom';
import { Spin } from 'antd';
import { api } from './api';
import type { AuthPayload, BuildInfo, User, UserSettings } from './types';

interface AuthState {
  user: User | null;
  settings: UserSettings | null;
  build: BuildInfo | null;
  loading: boolean;
  setAuth: (payload: AuthPayload) => void;
  reload: () => Promise<void>;
  logout: () => Promise<void>;
}

const AuthContext = createContext<AuthState | null>(null);

export function AuthProvider({ children }: { children: ReactNode }) {
  const [user, setUser] = useState<User | null>(null);
  const [settings, setSettings] = useState<UserSettings | null>(null);
  const [build, setBuild] = useState<BuildInfo | null>(null);
  const [loading, setLoading] = useState(true);

  async function reload() {
    try {
      const payload = await api.me();
      setUser(payload.user);
      setSettings(payload.settings);
      setBuild(payload.build ?? null);
    } catch {
      setUser(null);
      setSettings(null);
      setBuild(null);
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => {
    void reload();
  }, []);

  const value = useMemo<AuthState>(
    () => ({
      user,
      settings,
      build,
      loading,
      setAuth: (payload) => {
        setUser(payload.user);
        setSettings(payload.settings);
        setBuild(payload.build ?? null);
      },
      reload,
      logout: async () => {
        await api.logout().catch(() => undefined);
        setUser(null);
        setSettings(null);
        setBuild(null);
      },
    }),
    [user, settings, build, loading],
  );

  return <AuthContext.Provider value={value}>{children}</AuthContext.Provider>;
}

export function useAuth(): AuthState {
  const ctx = useContext(AuthContext);
  if (!ctx) throw new Error('AuthProvider missing');
  return ctx;
}

export function RequireAuth({ children }: { children: ReactNode }) {
  const { user, loading } = useAuth();
  const location = useLocation();
  if (loading) {
    return (
      <div style={{ minHeight: '100vh', display: 'grid', placeItems: 'center' }}>
        <Spin size="large" />
      </div>
    );
  }
  if (!user) return <Navigate to="/login" replace state={{ from: location.pathname + location.search }} />;
  return <>{children}</>;
}
