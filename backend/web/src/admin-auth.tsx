import { createContext, useContext, useEffect, useMemo, useState } from 'react';
import type { ReactNode } from 'react';
import { Navigate, useLocation } from 'react-router-dom';
import { Spin } from 'antd';
import { adminApi } from './admin-api';
import type { AdminMe } from './admin-api';

interface AdminAuthState {
  admin: AdminMe | null;
  loading: boolean;
  setAdmin: (admin: AdminMe) => void;
  reload: () => Promise<void>;
  logout: () => Promise<void>;
}

const AdminAuthContext = createContext<AdminAuthState | null>(null);

export function AdminAuthProvider({ children }: { children: ReactNode }) {
  const [admin, setAdmin] = useState<AdminMe | null>(null);
  const [loading, setLoading] = useState(true);

  async function reload() {
    try {
      setAdmin(await adminApi.me());
    } catch {
      setAdmin(null);
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void reload(); }, []);

  const value = useMemo<AdminAuthState>(() => ({
    admin, loading, setAdmin, reload,
    logout: async () => {
      await adminApi.logout().catch(() => undefined);
      setAdmin(null);
    },
  }), [admin, loading]);

  return <AdminAuthContext.Provider value={value}>{children}</AdminAuthContext.Provider>;
}

export function useAdminAuth(): AdminAuthState {
  const ctx = useContext(AdminAuthContext);
  if (!ctx) throw new Error('AdminAuthProvider missing');
  return ctx;
}

export function RequireAdmin({ children }: { children: ReactNode }) {
  const { admin, loading } = useAdminAuth();
  const location = useLocation();
  if (loading) return <div style={{ minHeight: '100vh', display: 'grid', placeItems: 'center' }}><Spin size="large" /></div>;
  if (!admin) return <Navigate to="/login" replace state={{ from: location.pathname }} />;
  return <>{children}</>;
}
