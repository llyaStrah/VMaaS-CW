import { useCallback, useEffect, useMemo, useState } from 'react';
import { Link, useParams } from 'react-router-dom';
import { request } from '../api';
import { Sparkline } from '../components/Sparkline';
import { StatusBadge } from '../components/StatusBadge';
import type { MetricSample, OrderDetail, OrderEvent } from '../types';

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

const metricTitles: Record<string, { label: string; unit: string }> = {
  vm_cpu_usage_ratio: { label: 'Загрузка CPU', unit: 'ratio' },
  vm_memory_bytes: { label: 'Потребление памяти', unit: 'bytes' },
  vm_state: { label: 'Состояние VM', unit: 'state' },
};

export function VmDetail() {
  const { id = '' } = useParams();
  const [order, setOrder] = useState<OrderDetail | null>(null);
  const [events, setEvents] = useState<OrderEvent[]>([]);
  const [metrics, setMetrics] = useState<MetricSample[]>([]);
  const [error, setError] = useState('');
  const [notice, setNotice] = useState('');
  const [busy, setBusy] = useState(false);

  const load = useCallback(async () => {
    try {
      const [detail, history, samples] = await Promise.all([
        request<OrderDetail>(`/api/v1/orders/${id}`),
        request<{ items: OrderEvent[] }>(`/api/v1/orders/${id}/events`),
        request<{ items: MetricSample[] }>(`/api/v1/vms/${id}/metrics`),
      ]);
      setOrder(detail);
      setEvents(history.items);
      setMetrics(samples.items);
      setError('');
    } catch (failure) {
      setError(failure instanceof Error ? failure.message : 'Не удалось загрузить заказ');
    }
  }, [id]);

  useEffect(() => {
    void load();
    const timer = window.setInterval(load, 5000);
    return () => window.clearInterval(timer);
  }, [load]);

  const act = async (path: string, body: unknown, message: string) => {
    setBusy(true);
    setNotice('');
    try {
      await request(path, { method: 'POST', body });
      setNotice(message);
      await load();
    } catch (failure) {
      setNotice(failure instanceof Error ? failure.message : 'Операция отклонена');
    } finally {
      setBusy(false);
    }
  };

  const series = useMemo(() => {
    const grouped = new Map<string, number[]>();
    for (const sample of metrics) {
      // Only the metrics above get a tile; libvirt-exporter has no domain uptime,
      // so leftover synthetic vm_uptime_seconds samples are not displayed.
      if (!(sample.metricName in metricTitles)) continue;
      const values = grouped.get(sample.metricName) ?? [];
      values.push(sample.value);
      grouped.set(sample.metricName, values.slice(-60));
    }
    return grouped;
  }, [metrics]);

  if (error) return <div className="message error">{error}</div>;
  if (!order) return <div className="panel">Загрузка карточки…</div>;

  const actions = (() => {
    if (order.state === 'FAILED') {
      return [
        <button
          key="retry"
          className="button secondary"
          disabled={busy}
          onClick={() => void act(`/api/v1/orders/${id}/retry`, {}, 'Создан повторный заказ')}
        >
          Повторить заказ
        </button>,
      ];
    }
    if (order.state === 'READY') {
      return [
        <button
          key="reboot"
          className="button secondary"
          disabled={busy}
          onClick={() => void act(`/api/v1/vms/${id}/actions`, { action: 'reboot' }, 'Перезагрузка запрошена')}
        >
          Перезагрузить
        </button>,
        <button
          key="stop"
          className="button secondary"
          disabled={busy}
          onClick={() => void act(`/api/v1/vms/${id}/actions`, { action: 'stop' }, 'Остановка запрошена')}
        >
          Остановить
        </button>,
        <button
          key="delete"
          className="button danger"
          disabled={busy}
          onClick={() => void act(`/api/v1/vms/${id}/actions`, { action: 'delete' }, 'Удаление запрошено')}
        >
          Удалить
        </button>,
      ];
    }
    if (order.state === 'STOPPED') {
      return [
        <button
          key="start"
          className="button secondary"
          disabled={busy}
          onClick={() => void act(`/api/v1/vms/${id}/actions`, { action: 'start' }, 'Запуск запрошен')}
        >
          Запустить
        </button>,
        <button
          key="delete"
          className="button danger"
          disabled={busy}
          onClick={() => void act(`/api/v1/vms/${id}/actions`, { action: 'delete' }, 'Удаление запрошено')}
        >
          Удалить
        </button>,
      ];
    }
    return [];
  })();

  return (
    <section className="panel">
      <div className="section-heading">
        <div>
          <div className="eyebrow">КАРТОЧКА ЗАКАЗА</div>
          <h2>{order.vmName}</h2>
          <p className="mono">{order.orderId}</p>
        </div>
        <Link className="button secondary" to="/orders">
          ← К списку
        </Link>
      </div>

      <div className="detail-head">
        <StatusBadge state={order.state} />
        {order.failureCode && <span className="failure">Код отказа: {order.failureCode}</span>}
      </div>

      <div className="detail-grid">
        <div className="detail-cell">
          <span>Проект</span>
          <b>{order.projectName}</b>
        </div>
        <div className="detail-cell">
          <span>Конфигурация</span>
          <b>{order.flavor.name}</b>
        </div>
        <div className="detail-cell">
          <span>Образ</span>
          <b>{order.image}</b>
        </div>
        <div className="detail-cell">
          <span>Процессор</span>
          <b>{order.flavor.vcpu} vCPU</b>
        </div>
        <div className="detail-cell">
          <span>Память / диск</span>
          <b>
            {Math.round(order.flavor.memoryMb / 1024)} ГБ / {order.flavor.diskGb} ГБ
          </b>
        </div>
        <div className="detail-cell">
          <span>ID провайдера</span>
          <b>{order.providerVmId || 'Назначается при развертывании'}</b>
        </div>
        <div className="detail-cell">
          <span>Внутренний IP</span>
          <b>{order.privateIp || 'Пока не назначен'}</b>
        </div>
        <div className="detail-cell">
          <span>Correlation ID</span>
          <b className="mono">{order.correlationId}</b>
        </div>
        <div className="detail-cell">
          <span>Создана</span>
          <b>{formatDate(order.createdAt)}</b>
        </div>
        <div className="detail-cell">
          <span>Обновлена</span>
          <b>{formatDate(order.updatedAt)}</b>
        </div>
      </div>

      {actions.length > 0 && <div className="dialog-actions">{actions}</div>}
      {notice && <div className="message success">{notice}</div>}

      <div className="detail-section">
        <h3>Метрики мониторинга</h3>
        <div className="charts">
          {[...series.entries()].map(([name, values]) => (
            <Sparkline
              key={name}
              values={values}
              label={metricTitles[name]?.label ?? name}
              unit={metricTitles[name]?.unit ?? ''}
            />
          ))}
          {series.size === 0 && <p>Метрики ещё не получены: сбор выполняется фоновым worker.</p>}
        </div>
      </div>

      <div className="detail-section">
        <h3>История состояний</h3>
        <ul className="activity-list">
          {events.map((event, index) => (
            <li key={`${event.eventType}-${index}`}>
              <b>{event.fromState ? `${event.fromState} → ${event.toState}` : event.toState}</b> ·{' '}
              {event.eventType}
              <small>{formatDate(event.occurredAt)}</small>
            </li>
          ))}
          {events.length === 0 && <li>История пока пуста.</li>}
        </ul>
      </div>
    </section>
  );
}
