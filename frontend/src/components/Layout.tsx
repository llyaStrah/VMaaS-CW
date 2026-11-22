import { useEffect, useState } from 'react';
import { NavLink, Outlet } from 'react-router-dom';
import { api } from '../api';
import { useAuth } from '../auth';

const links = [
  { to: '/', label: 'Обзор', icon: '▦', end: true },
  { to: '/create', label: 'Создать VM', icon: '＋' },
  { to: '/orders', label: 'Заказы', icon: '▤' },
  { to: '/vms', label: 'Виртуальные машины', icon: '◉' },
  { to: '/quotas', label: 'Квоты', icon: '⌘' },
];

export function Layout() {
  const { user, logout } = useAuth();
  const [provider, setProvider] = useState('');

  useEffect(() => {
    api
      .runtime()
      .then((runtime) =>
        setProvider(
          runtime.computeProvider === 'libvirt'
            ? 'Провайдер: libvirt / QEMU-KVM'
            : 'Режим демонстрации: mock',
        ),
      )
      .catch(() => setProvider('Провайдер недоступен'));
  }, []);

  const staff = user?.roles.some((role) => role === 'ADMIN' || role === 'OPERATOR') ?? false;
  const admin = user?.roles.includes('ADMIN') ?? false;
  const initials = (user?.displayName ?? '?')
    .split(' ')
    .map((part) => part.charAt(0).toUpperCase())
    .slice(0, 2)
    .join('');

  return (
    <div className="shell">
      <aside className="sidebar">
        <NavLink className="brand" to="/">
          <span className="brand-mark">V</span>
          <span>
            cloud<span className="brand-light">desk</span>
            <small>VMaaS CONTROL PANEL</small>
          </span>
        </NavLink>
        <div className="nav-label">РАБОЧАЯ ОБЛАСТЬ</div>
        <nav>
          {links.map((link) => (
            <NavLink
              key={link.to}
              to={link.to}
              end={link.end}
              className={({ isActive }) => (isActive ? 'nav-link active' : 'nav-link')}
            >
              <span>{link.icon}</span> {link.label}
            </NavLink>
          ))}
          {staff && (
            <NavLink
              to="/audit"
              className={({ isActive }) => (isActive ? 'nav-link active' : 'nav-link')}
            >
              <span>☰</span> Аудит
            </NavLink>
          )}
          {admin && (
            <>
              <NavLink
                to="/admin/projects"
                className={({ isActive }) => (isActive ? 'nav-link active' : 'nav-link')}
              >
                <span>◫</span> Проекты и участники
              </NavLink>
              <NavLink
                to="/admin/users"
                className={({ isActive }) => (isActive ? 'nav-link active' : 'nav-link')}
              >
                <span>◍</span> Пользователи и роли
              </NavLink>
              <NavLink
                to="/admin/catalog"
                className={({ isActive }) => (isActive ? 'nav-link active' : 'nav-link')}
              >
                <span>▣</span> Каталог
              </NavLink>
            </>
          )}
        </nav>
        <div className="sidebar-bottom">
          <span className="online-dot"></span> Среда активна
          <small>{provider}</small>
        </div>
      </aside>
      <main>
        <header className="topbar">
          <div>
            <span className="crumb">Рабочая область</span>
            <strong> / VMaaS</strong>
          </div>
          <div className="profile">
            <span className="avatar">{initials}</span>
            <span>
              <b>{user?.displayName}</b>
              <small>{user?.email}</small>
            </span>
            <button className="logout" onClick={() => void logout()}>
              Выйти
            </button>
          </div>
        </header>
        <div className="content">
          <Outlet />
        </div>
      </main>
    </div>
  );
}
