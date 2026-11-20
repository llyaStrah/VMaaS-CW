import { useEffect, useState } from 'react';
import { adminApi } from '../api';
import type { AdminProject, ProjectMember, Quota, UserSummary } from '../types';

const RESOURCES = ['VCPU', 'MEMORY_MB', 'DISK_GB', 'INSTANCE'] as const;
const DECIMAL = new Intl.NumberFormat('ru-RU');

const resourceTitle: Record<string, string> = {
  VCPU: 'vCPU',
  MEMORY_MB: 'Память, МБ',
  DISK_GB: 'Диск, ГБ',
  INSTANCE: 'Экземпляры',
};

const statusTitle: Record<string, string> = {
  ACTIVE: 'Активен',
  SUSPENDED: 'Приостановлен',
  ARCHIVED: 'Архив',
};

type Message = { kind: 'success' | 'error'; text: string };

export function AdminProjects() {
  const [projects, setProjects] = useState<AdminProject[]>([]);
  const [search, setSearch] = useState('');
  const [selected, setSelected] = useState<number | null>(null);
  const [members, setMembers] = useState<ProjectMember[]>([]);
  const [quotas, setQuotas] = useState<Quota[]>([]);
  const [quotaDraft, setQuotaDraft] = useState<Record<string, string>>({});
  const [newName, setNewName] = useState('');
  const [createName, setCreateName] = useState('');
  const [createOwner, setCreateOwner] = useState('');
  const [memberSearch, setMemberSearch] = useState('');
  const [userOptions, setUserOptions] = useState<UserSummary[]>([]);
  const [memberUser, setMemberUser] = useState('');
  const [memberRole, setMemberRole] = useState('MEMBER');
  const [message, setMessage] = useState<Message | null>(null);
  const [busy, setBusy] = useState(false);

  const selectedProject = projects.find((project) => project.id === selected) ?? null;

  const fail = (error: unknown, fallback: string) =>
    setMessage({ kind: 'error', text: error instanceof Error ? error.message : fallback });

  const loadProjects = async (keepSelection = true) => {
    try {
      const response = await adminApi.projects(search);
      setProjects(response.items);
      const stillThere = keepSelection && response.items.some((project) => project.id === selected);
      if (!stillThere) setSelected(response.items[0]?.id ?? null);
    } catch (error) {
      fail(error, 'Не удалось загрузить проекты');
    }
  };

  useEffect(() => {
    void loadProjects(false);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [search]);

  useEffect(() => {
    if (selected === null) {
      setMembers([]);
      setQuotas([]);
      setQuotaDraft({});
      return;
    }
    let active = true;
    void (async () => {
      try {
        const [memberResponse, quotaResponse] = await Promise.all([
          adminApi.members(selected),
          adminApi.quotas(selected),
        ]);
        if (!active) return;
        setMembers(memberResponse.items);
        setQuotas(quotaResponse.items);
        const draft: Record<string, string> = {};
        for (const resource of RESOURCES) {
          const quota = quotaResponse.items.find((item) => item.resource === resource);
          draft[resource] = String(quota?.limit ?? 0);
        }
        setQuotaDraft(draft);
      } catch (error) {
        if (active) fail(error, 'Не удалось загрузить проект');
      }
    })();
    return () => {
      active = false;
    };
  }, [selected]);

  // Every mutation follows the same shape: lock the screen, run the request,
  // report the outcome. Keeps the handlers below to a couple of lines.
  const run = async (action: () => Promise<void>, success: string, failure: string) => {
    setBusy(true);
    setMessage(null);
    try {
      await action();
      setMessage({ kind: 'success', text: success });
    } catch (error) {
      fail(error, failure);
    } finally {
      setBusy(false);
    }
  };

  const createProject = (event: React.FormEvent) => {
    event.preventDefault();
    const name = createName.trim();
    if (!name) return;
    return run(
      async () => {
        const created = await adminApi.createProject({
          name,
          ownerEmail: createOwner.trim() || undefined,
        });
        setCreateName('');
        setCreateOwner('');
        await loadProjects(false);
        setSelected(created.id);
      },
      `Проект «${name}» создан.`,
      'Не удалось создать проект',
    );
  };

  const renameProject = (event: React.FormEvent) => {
    event.preventDefault();
    const name = newName.trim();
    if (!selected || !name) return;
    return run(
      async () => {
        await adminApi.updateProject(selected, { name });
        setNewName('');
        await loadProjects();
      },
      `Проект переименован в «${name}».`,
      'Не удалось переименовать проект',
    );
  };

  const changeStatus = (status: string) => {
    if (!selected) return;
    return run(
      async () => {
        await adminApi.updateProject(selected, { status });
        await loadProjects();
      },
      `Статус проекта: ${statusTitle[status] ?? status}.`,
      'Не удалось изменить статус',
    );
  };

  const searchUsers = async () => {
    try {
      const response = await adminApi.users(memberSearch.trim());
      setUserOptions(response.items.filter((user) => user.status === 'ACTIVE'));
      setMemberUser(response.items.find((user) => user.status === 'ACTIVE')?.id ?? '');
    } catch (error) {
      fail(error, 'Не удалось найти пользователей');
    }
  };

  const addMember = (event: React.FormEvent) => {
    event.preventDefault();
    if (!selected || !memberUser) return;
    return run(
      async () => {
        await adminApi.setMember(selected, memberUser, memberRole);
        setMemberSearch('');
        setUserOptions([]);
        setMemberUser('');
        const response = await adminApi.members(selected);
        setMembers(response.items);
        await loadProjects();
      },
      'Участник сохранён.',
      'Не удалось изменить участника',
    );
  };

  const changeMemberRole = (member: ProjectMember, role: string) => {
    if (!selected) return;
    return run(
      async () => {
        await adminApi.setMember(selected, member.userId, role);
        const response = await adminApi.members(selected);
        setMembers(response.items);
      },
      `Роль ${member.email}: ${role}.`,
      'Не удалось изменить роль',
    );
  };

  const removeMember = (member: ProjectMember) => {
    if (!selected) return;
    return run(
      async () => {
        await adminApi.removeMember(selected, member.userId);
        const response = await adminApi.members(selected);
        setMembers(response.items);
        await loadProjects();
      },
      `${member.email} удалён из проекта.`,
      'Не удалось удалить участника',
    );
  };

  const saveQuotas = (event: React.FormEvent) => {
    event.preventDefault();
    if (!selected) return;
    const limits: Record<string, number> = {};
    for (const resource of RESOURCES) limits[resource] = Number(quotaDraft[resource] ?? 0);
    return run(
      async () => {
        const response = await adminApi.updateQuotas(selected, limits);
        setQuotas(response.items);
      },
      'Квоты обновлены.',
      'Не удалось обновить квоты',
    );
  };

  return (
    <>
      <section className="panel">
        <div className="section-heading">
          <div>
            <div className="eyebrow">АДМИНИСТРИРОВАНИЕ</div>
            <h2>Проекты</h2>
            <p>Создание проектов, владелец, состояние и объём ресурсов.</p>
          </div>
        </div>

        <form className="filters" onSubmit={createProject}>
          <label>
            Название проекта
            <input
              value={createName}
              onChange={(event) => setCreateName(event.target.value)}
              required
              maxLength={120}
              placeholder="например, Analytics"
            />
          </label>
          <label>
            Владелец (email)
            <input
              value={createOwner}
              onChange={(event) => setCreateOwner(event.target.value)}
              maxLength={254}
              placeholder="owner@example.local"
            />
          </label>
          <div className="admin-action">
            <button className="button primary" type="submit" disabled={busy}>
              Создать проект
            </button>
          </div>
        </form>

        <div className="filters">
          <label>
            Поиск
            <input
              value={search}
              onChange={(event) => setSearch(event.target.value)}
              placeholder="Название проекта"
            />
          </label>
        </div>

        {message && <div className={`message ${message.kind}`}>{message.text}</div>}

        <div className="table-wrap">
          <table>
            <thead>
              <tr>
                <th>ПРОЕКТ</th>
                <th>СТАТУС</th>
                <th>ВЛАДЕЛЕЦ</th>
                <th>УЧАСТНИКИ</th>
                <th>ЗАКАЗЫ</th>
                <th />
              </tr>
            </thead>
            <tbody>
              {projects.map((project) => (
                <tr key={project.id} className={project.id === selected ? 'row-selected' : ''}>
                  <td>{project.name}</td>
                  <td>{statusTitle[project.status] ?? project.status}</td>
                  <td>{project.ownerEmail || '—'}</td>
                  <td>{DECIMAL.format(project.members)}</td>
                  <td>{DECIMAL.format(project.orders)}</td>
                  <td className="row-actions">
                    <button className="button secondary" onClick={() => setSelected(project.id)}>
                      Открыть
                    </button>
                  </td>
                </tr>
              ))}
              {projects.length === 0 && (
                <tr>
                  <td colSpan={6} className="empty">
                    Проектов не найдено.
                  </td>
                </tr>
              )}
            </tbody>
          </table>
        </div>
      </section>

      {selectedProject && (
        <section className="panel">
          <div className="section-heading">
            <div>
              <div className="eyebrow">ПРОЕКТ #{selectedProject.id}</div>
              <h2>{selectedProject.name}</h2>
              <p>
                Статус: {statusTitle[selectedProject.status] ?? selectedProject.status}. Изменения
                применяются сразу и попадают в журнал аудита.
              </p>
            </div>
          </div>

          <div className="admin-columns">
            <form className="admin-block" onSubmit={renameProject}>
              <h3>Переименование</h3>
              <label>
                Новое название
                <input
                  value={newName}
                  onChange={(event) => setNewName(event.target.value)}
                  maxLength={120}
                  placeholder={selectedProject.name}
                />
              </label>
              <button className="button secondary" type="submit" disabled={busy || !newName.trim()}>
                Переименовать
              </button>
            </form>

            <div className="admin-block">
              <h3>Состояние</h3>
              <div className="row-actions">
                {['ACTIVE', 'SUSPENDED', 'ARCHIVED'].map((status) => (
                  <button
                    key={status}
                    className="button secondary"
                    disabled={busy || selectedProject.status === status}
                    onClick={() => void changeStatus(status)}
                  >
                    {statusTitle[status]}
                  </button>
                ))}
              </div>
              <p className="secure-note">
                Приостановленный или архивный проект недоступен для новых заказов.
              </p>
            </div>
          </div>

          <h3>Участники и роли</h3>
          <form className="filters" onSubmit={addMember}>
            <label>
              Найти пользователя
              <span className="inline-input">
                <input
                  value={memberSearch}
                  onChange={(event) => setMemberSearch(event.target.value)}
                  placeholder="email или имя"
                />
                <button className="button secondary" type="button" onClick={() => void searchUsers()}>
                  Найти
                </button>
              </span>
            </label>
            <label>
              Пользователь
              <select
                value={memberUser}
                onChange={(event) => setMemberUser(event.target.value)}
                disabled={userOptions.length === 0}
              >
                {userOptions.length === 0 && <option value="">Сначала выполните поиск</option>}
                {userOptions.map((user) => (
                  <option key={user.id} value={user.id}>
                    {user.email} · {user.displayName}
                  </option>
                ))}
              </select>
            </label>
            <label>
              Роль
              <select value={memberRole} onChange={(event) => setMemberRole(event.target.value)}>
                <option value="OWNER">OWNER</option>
                <option value="MEMBER">MEMBER</option>
                <option value="VIEWER">VIEWER</option>
              </select>
            </label>
            <div className="admin-action">
              <button className="button primary" type="submit" disabled={busy || !memberUser}>
                Добавить или изменить
              </button>
            </div>
          </form>

          <div className="table-wrap">
            <table>
              <thead>
                <tr>
                  <th>EMAIL</th>
                  <th>ИМЯ</th>
                  <th>РОЛЬ</th>
                  <th>В ПРОЕКТЕ С</th>
                  <th />
                </tr>
              </thead>
              <tbody>
                {members.map((member) => (
                  <tr key={member.userId}>
                    <td>{member.email}</td>
                    <td>{member.displayName}</td>
                    <td>
                      <select
                        value={member.role}
                        disabled={busy}
                        onChange={(event) => void changeMemberRole(member, event.target.value)}
                      >
                        <option value="OWNER">OWNER</option>
                        <option value="MEMBER">MEMBER</option>
                        <option value="VIEWER">VIEWER</option>
                      </select>
                    </td>
                    <td>{new Date(member.joinedAt).toLocaleDateString('ru-RU')}</td>
                    <td className="row-actions">
                      <button
                        className="button danger"
                        disabled={busy}
                        onClick={() => void removeMember(member)}
                      >
                        Удалить
                      </button>
                    </td>
                  </tr>
                ))}
                {members.length === 0 && (
                  <tr>
                    <td colSpan={5} className="empty">
                      В проекте нет участников.
                    </td>
                  </tr>
                )}
              </tbody>
            </table>
          </div>

          <h3>Квоты</h3>
          <form onSubmit={saveQuotas}>
            <div className="form-grid">
              {RESOURCES.map((resource) => {
                const quota = quotas.find((item) => item.resource === resource);
                return (
                  <label key={resource}>
                    {resourceTitle[resource]}
                    <input
                      type="number"
                      min={0}
                      max={1000000000}
                      value={quotaDraft[resource] ?? '0'}
                      onChange={(event) =>
                        setQuotaDraft((current) => ({ ...current, [resource]: event.target.value }))
                      }
                    />
                    <small className="quota-left">Использовано: {quota?.used ?? 0}</small>
                  </label>
                );
              })}
            </div>
            <div className="form-bottom">
              <span className="secure-note">Лимит не может быть ниже текущего потребления.</span>
              <button className="button primary" type="submit" disabled={busy}>
                Сохранить квоты
              </button>
            </div>
          </form>
        </section>
      )}
    </>
  );
}
