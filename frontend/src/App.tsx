import { HashRouter, Navigate, Route, Routes } from 'react-router-dom';
import { AuthProvider, useAuth } from './auth';
import { Layout } from './components/Layout';
import { AdminCatalog } from './pages/AdminCatalog';
import { AdminProjects } from './pages/AdminProjects';
import { AdminUsers } from './pages/AdminUsers';
import { Audit } from './pages/Audit';
import { CreateOrder } from './pages/CreateOrder';
import { Login } from './pages/Login';
import { Orders } from './pages/Orders';
import { Overview } from './pages/Overview';
import { Quotas } from './pages/Quotas';
import { VirtualMachines } from './pages/VirtualMachines';
import { VmDetail } from './pages/VmDetail';

function Shell() {
  const { user, loading } = useAuth();

  if (loading) {
    return (
      <div className="boot">
        <span className="online-dot"></span> Загрузка сессии…
      </div>
    );
  }
  if (!user) return <Login />;

  return (
    <Routes>
      <Route element={<Layout />}>
        <Route index element={<Overview />} />
        <Route path="create" element={<CreateOrder />} />
        <Route path="orders" element={<Orders />} />
        <Route path="orders/:id" element={<VmDetail />} />
        <Route path="vms" element={<VirtualMachines />} />
        <Route path="vms/:id" element={<VmDetail />} />
        <Route path="quotas" element={<Quotas />} />
        <Route path="admin/projects" element={<AdminProjects />} />
        <Route path="admin/users" element={<AdminUsers />} />
        <Route path="admin/catalog" element={<AdminCatalog />} />
        <Route path="audit" element={<Audit />} />
        <Route path="*" element={<Navigate to="/" replace />} />
      </Route>
    </Routes>
  );
}

export default function App() {
  return (
    <HashRouter>
      <AuthProvider>
        <Shell />
      </AuthProvider>
    </HashRouter>
  );
}
