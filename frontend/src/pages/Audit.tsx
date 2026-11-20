import { useEffect, useState } from 'react';
import { request } from '../api';
import type { AuditEntry, Paged } from '../types';

const formatDate = (value: string) =>
  value
    ? new Date(value).toLocaleString('ru-RU', {
        day: '2-digit',
        month: 'short',
        hour: '2-digit',
        minute: '2-digit',
        second: '2-digit',
      })
    : '—';

export function Audit() {
  const [action, setAction] = useState('');
  const [objectType, setObjectType] = useState('');
  const [correlationId, setCorrelationId] = useState('');
  const [page, setPage] = useState(1);
  const [data, setData] = useState<Paged<AuditEntry> | null>(null);
  const [error, setError] = useState('');

  useEffect(() => {
    let active = true;
    const query = new URLSearchParams({ page: String(page), pageSize: '50' });
    if (action) query.set('action', action);
    if (objectType) query.set('objectType', objectType);
    if (correlationId) query.set('correlationId', correlationId);
    request<Paged<AuditEntry>>(`/api/v1/admin/audit?${query.toString()}`)
      .then((response) => {
        if (active) {
          setData(response);
          setError('');
        }
      })
      .catch((failure) => {
        if (active) setError(failure instanceof Error ? failure.message : 'Не удалось загрузить аудит');
      });
    return () => {
      active = false;
    };
  }, [action, objectType, correlationId, page]);

  return (
    <section className="panel">
      <div className="section-heading">
        <div>
          <div className="eyebrow">ОПЕРАТОРСКАЯ ОЧЕРЕДЬ</div>
          <h2>Аудит операций</h2>
          <p>Журнал бизнес-операций с фильтрами по действию, объекту и correlation ID.</p>
        </div>
      </div>

      <div className="filters">
        <label>
          Действие
          <input
            value={action}
            onChange={(event) => {
              setAction(event.target.value.toUpperCase());
              setPage(1);
            }}
            placeholder="ORDER_CREATED"
          />
        </label>
        <label>
          Тип объекта
          <input
            value={objectType}
            onChange={(event) => {
              setObjectType(event.target.value.toUpperCase());
              setPage(1);
            }}
            placeholder="ORDER"
          />
        </label>
        <label>
          Correlation ID
          <input
            value={correlationId}
            onChange={(event) => {
              setCorrelationId(event.target.value.trim());
              setPage(1);
            }}
            placeholder="UUID"
          />
        </label>
      </div>

      {error && <div className="message error">{error}</div>}

      <div className="table-wrap">
        <table>
          <thead>
            <tr>
              <th>ВРЕМЯ</th>
              <th>ДЕЙСТВИЕ</th>
              <th>ОБЪЕКТ</th>
              <th>ПРОЕКТ</th>
              <th>АКТОР</th>
              <th>CORRELATION ID</th>
            </tr>
          </thead>
          <tbody>
            {(data?.items ?? []).map((entry) => (
              <tr key={entry.id}>
                <td>{formatDate(entry.occurredAt)}</td>
                <td>{entry.action}</td>
                <td>
                  {entry.objectType}
                  <span className="vm-sub mono">{entry.objectId}</span>
                </td>
                <td>{entry.projectName || '—'}</td>
                <td>{entry.actor}</td>
                <td className="mono">{entry.correlationId || '—'}</td>
              </tr>
            ))}
            {data && data.items.length === 0 && (
              <tr>
                <td colSpan={6} className="empty">
                  Записей не найдено.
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
        <span>Всего записей: {data?.total ?? 0}</span>
        <button
          className="button secondary"
          disabled={!!data && page * data.pageSize >= data.total}
          onClick={() => setPage((p) => p + 1)}
        >
          Вперед →
        </button>
      </div>
    </section>
  );
}
