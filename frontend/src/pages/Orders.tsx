import { useEffect, useMemo, useState } from 'react';
import { Link } from 'react-router-dom';
import { request } from '../api';
import { StatusBadge } from '../components/StatusBadge';
import type { OrderPage, Project } from '../types';

const states = [
  ['', 'Все состояния'],
  ['PENDING', 'Ожидает'],
  ['PROVISIONING', 'Развертывается'],
  ['READY', 'Готова'],
  ['STOPPED', 'Остановлена'],
  ['FAILED', 'Ошибка'],
  ['DELETED', 'Удалена'],
  ['CANCELLED', 'Отменена'],
] as const;

const activeStates = new Set(['PENDING', 'PROVISIONING', 'STARTING', 'STOPPING', 'DELETING']);

const formatDate = (value: string) =>
  value
    ? new Date(value).toLocaleString('ru-RU', {
        day: '2-digit',
        month: 'short',
        hour: '2-digit',
        minute: '2-digit',
      })
    : '—';

export function Orders() {
  const [projects, setProjects] = useState<Project[]>([]);
  const [projectId, setProjectId] = useState('');
  const [state, setState] = useState('');
  const [page, setPage] = useState(1);
  const [sort, setSort] = useState('createdAt,desc');
  const [data, setData] = useState<OrderPage | null>(null);
  const [error, setError] = useState('');

  useEffect(() => {
    request<{ items: Project[] }>('/api/v1/projects')
      .then((response) => setProjects(response.items))
      .catch(() => setProjects([]));
  }, []);

  useEffect(() => {
    let active = true;
    let timer = 0;
    const load = async () => {
      try {
        const query = new URLSearchParams({ page: String(page), pageSize: '20', sort });
        if (state) query.set('state', state);
        const path = projectId
          ? `/api/v1/projects/${projectId}/orders?${query.toString()}`
          : `/api/v1/orders?${query.toString()}`;
        const response = await request<OrderPage>(path);
        if (!active) return;
        setData(response);
        setError('');
        // Polling stops for terminal states, as required by the specification.
        if (!response.items.some((order) => activeStates.has(order.state))) {
          window.clearInterval(timer);
        }
      } catch (failure) {
        if (active) setError(failure instanceof Error ? failure.message : 'Не удалось загрузить заказы');
      }
    };
    void load();
    timer = window.setInterval(load, 4000);
    return () => {
      active = false;
      window.clearInterval(timer);
    };
  }, [page, projectId, state, sort]);

  const totalPages = useMemo(
    () => (data ? Math.max(1, Math.ceil(data.total / data.pageSize)) : 1),
    [data],
  );

  return (
    <section className="panel orders-panel">
      <div className="section-heading">
        <div>
          <div className="eyebrow">РЕЕСТР ЗАКАЗОВ</div>
          <h2>Заказы и виртуальные машины</h2>
          <p>Фильтры по проекту и состоянию, сортировка и постраничный вывод.</p>
        </div>
        <Link className="button primary" to="/create">
          ＋ Создать VM
        </Link>
      </div>

      <div className="filters">
        <label>
          Проект
          <select
            value={projectId}
            onChange={(event) => {
              setProjectId(event.target.value);
              setPage(1);
            }}
          >
            <option value="">Все доступные проекты</option>
            {projects.map((project) => (
              <option key={project.id} value={project.id}>
                {project.name}
              </option>
            ))}
          </select>
        </label>
        <label>
          Состояние
          <select
            value={state}
            onChange={(event) => {
              setState(event.target.value);
              setPage(1);
            }}
          >
            {states.map(([value, label]) => (
              <option key={value} value={value}>
                {label}
              </option>
            ))}
          </select>
        </label>
        <label>
          Сортировка
          <select value={sort} onChange={(event) => setSort(event.target.value)}>
            <option value="createdAt,desc">Сначала новые</option>
            <option value="createdAt,asc">Сначала старые</option>
            <option value="vmName,asc">По имени VM</option>
            <option value="state,asc">По состоянию</option>
          </select>
        </label>
      </div>

      {error && <div className="message error">{error}</div>}

      <div className="table-wrap">
        <table>
          <thead>
            <tr>
              <th>ВИРТУАЛЬНАЯ МАШИНА</th>
              <th>ПРОЕКТ</th>
              <th>КОНФИГУРАЦИЯ</th>
              <th>ОБРАЗ</th>
              <th>СОСТОЯНИЕ</th>
              <th>СОЗДАНА</th>
              <th></th>
            </tr>
          </thead>
          <tbody>
            {(data?.items ?? []).map((order) => (
              <tr key={order.orderId}>
                <td>
                  <span className="vm-name">{order.vmName}</span>
                  <span className="vm-sub">{order.orderId}</span>
                </td>
                <td>{order.projectName}</td>
                <td>{order.flavor}</td>
                <td>{order.image}</td>
                <td>
                  <StatusBadge state={order.state} />
                </td>
                <td>{formatDate(order.createdAt)}</td>
                <td>
                  <Link className="details-link" to={`/orders/${order.orderId}`}>
                    Подробнее
                  </Link>
                </td>
              </tr>
            ))}
            {data && data.items.length === 0 && (
              <tr>
                <td colSpan={7} className="empty">
                  По выбранным условиям заказов нет.
                </td>
              </tr>
            )}
          </tbody>
        </table>
      </div>

      <div className="pager">
        <button className="button secondary" disabled={page <= 1} onClick={() => setPage((p) => p - 1)}>
          ← Назад
        </button>
        <span>
          Страница {page} из {totalPages} · всего {data?.total ?? 0}
        </span>
        <button
          className="button secondary"
          disabled={page >= totalPages}
          onClick={() => setPage((p) => p + 1)}
        >
          Вперед →
        </button>
      </div>
    </section>
  );
}
