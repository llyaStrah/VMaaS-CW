import { useEffect, useState } from 'react';
import { adminApi } from '../api';
import { useAuth } from '../auth';
import type { GlobalRole, UserSummary } from '../types';

const statusTitle: Record<string, string> = {
  ACTIVE: 'Активна',
  DISABLED: 'Отключена',
};

type Message = { kind: 'success' | 'error'; text: string };

export function AdminUsers() {
  const { user: me } = useAuth();
  const [users, setUsers] = useState<UserSummary[]>([]);
  const [roles, setRoles] = useState<GlobalRole[]>([]);
  const [search, setSearch] = useState('');
  const [message, setMessage] = useState<Message | null>(null);
  const [busy, setBusy] = useState(false);

  const fail = (error: unknown, fallback: string) =>
    setMessage({ kind: 'error', text: error instanceof Error ? error.message : fallback });

  const loadUsers = async (query = search) => {
    try {
      const response = await adminApi.users(query.trim());
      setUsers(response.items);
    } catch (error) {
      fail(error, 'Не удалось загрузить учётные записи');
    }
  };

  useEffect(() => {
    adminApi
      .roles()
      .then((response) => setRoles(response.items))
      .catch((error) => fail(error, 'Не удалось загрузить роли'));
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  useEffect(() => {
    void loadUsers(search);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [search]);

  const run = async (action: () => Promise<UserSummary>, success: string, failure: string) => {
    setBusy(true);
    setMessage(null);
    try {
      const updated = await action();
      setUsers((current) => current.map((item) => (item.id === updated.id ? updated : item)));
      setMessage({ kind: 'success', text: success });
    } catch (error) {
      fail(error, failure);
    } finally {
      setBusy(false);
    }
  };

  const toggleRole = (user: UserSummary, code: string) => {
    const next = user.roles.includes(code)
      ? user.roles.filter((role) => role !== code)
      : [...user.roles, code].sort();
    if (next.length === 0) {
      setMessage({ kind: 'error', text: 'У учётной записи должна остаться хотя бы одна роль.' });
      return;
    }
    return run(
      () => adminApi.updateUser(user.id, { roles: next }),
      `Роли ${user.email}: ${next.join(', ')}.`,
      'Не удалось изменить роли',
    );
  };

  const toggleStatus = (user: UserSummary) => {
    const status = user.status === 'ACTIVE' ? 'DISABLED' : 'ACTIVE';
    return run(
      () => adminApi.updateUser(user.id, { status }),
      status === 'DISABLED'
        ? `${user.email} отключена, refresh-токены отозваны.`
        : `${user.email} снова активна.`,
      'Не удалось изменить статус',
    );
  };

  return (
    <section className="panel">
      <div className="section-heading">
        <div>
          <div className="eyebrow">АДМИНИСТРИРОВАНИЕ</div>
          <h2>Пользователи и роли</h2>
          <p>
            Глобальные роли определяют доступ к административным разделам. Отключение
            учётной записи сразу блокирует вход и отзывает все refresh-токены.
          </p>
        </div>
      </div>

      <div className="filters">
        <label>
          Поиск
          <input
            value={search}
            onChange={(event) => setSearch(event.target.value)}
            placeholder="email или имя"
          />
        </label>
      </div>

      {message && <div className={`message ${message.kind}`}>{message.text}</div>}

      <div className="table-wrap">
        <table>
          <thead>
            <tr>
              <th>EMAIL</th>
              <th>ИМЯ</th>
              <th>СТАТУС</th>
              <th>ГЛОБАЛЬНЫЕ РОЛИ</th>
              <th />
            </tr>
          </thead>
          <tbody>
            {users.map((user) => {
              const self = user.id === me?.id;
              return (
                <tr key={user.id}>
                  <td>{user.email}</td>
                  <td>{user.displayName}</td>
                  <td>{statusTitle[user.status] ?? user.status}</td>
                  <td className="row-actions">
                    {roles.map((role) => (
                      <button
                        key={role.code}
                        className={`button ${
                          user.roles.includes(role.code) ? 'primary' : 'secondary'
                        }`}
                        title={role.name}
                        disabled={busy}
                        onClick={() => void toggleRole(user, role.code)}
                      >
                        {role.code}
                      </button>
                    ))}
                  </td>
                  <td className="row-actions">
                    <button
                      className={`button ${user.status === 'ACTIVE' ? 'danger' : 'secondary'}`}
                      disabled={busy || (self && user.status === 'ACTIVE')}
                      title={
                        self && user.status === 'ACTIVE'
                          ? 'Нельзя отключить собственную учётную запись'
                          : undefined
                      }
                      onClick={() => void toggleStatus(user)}
                    >
                      {user.status === 'ACTIVE' ? 'Отключить' : 'Включить'}
                    </button>
                  </td>
                </tr>
              );
            })}
            {users.length === 0 && (
              <tr>
                <td colSpan={5} className="empty">
                  Учётных записей не найдено.
                </td>
              </tr>
            )}
          </tbody>
        </table>
      </div>
    </section>
  );
}
