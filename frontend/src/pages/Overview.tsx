import { useEffect, useState } from 'react';
import { Link } from 'react-router-dom';
import { request } from '../api';
import { StatusBadge } from '../components/StatusBadge';
import type { Flavor, OrderPage } from '../types';

const formatDate = (value: string) =>
  value
    ? new Date(value).toLocaleString('ru-RU', {
        day: '2-digit',
        month: 'short',
        hour: '2-digit',
        minute: '2-digit',
      })
    : '—';

export function Overview() {
  const [orders, setOrders] = useState<OrderPage | null>(null);
  const [flavors, setFlavors] = useState<Flavor[]>([]);
  const [error, setError] = useState('');

  useEffect(() => {
    let active = true;
    const load = async () => {
      try {
        const [page, catalog] = await Promise.all([
          request<OrderPage>('/api/v1/orders?pageSize=6'),
          request<{ items: Flavor[] }>('/api/v1/catalog/flavors'),
        ]);
        if (!active) return;
        setOrders(page);
        setFlavors(catalog.items);
        setError('');
      } catch (failure) {
        if (active) setError(failure instanceof Error ? failure.message : 'Не удалось загрузить сводку');
      }
    };
    void load();
    const timer = window.setInterval(load, 5000);
    return () => {
      active = false;
      window.clearInterval(timer);
    };
  }, []);

  const byState = orders?.summary?.byState ?? {};
  const inProgress = (byState.PENDING ?? 0) + (byState.PROVISIONING ?? 0);

  return (
    <>
      <section className="hero">
        <div>
          <div className="eyebrow">
            <span className="online-dot"></span> ЛОКАЛЬНЫЙ КОНТУР ВИРТУАЛИЗАЦИИ
          </div>
          <h1>
            Виртуальные машины
            <br />
            <span>под вашим контролем.</span>
          </h1>
          <p>Заказывайте ресурсы и следите за развертыванием в одном месте.</p>
          <Link className="button primary" to="/create">
            ＋&nbsp; Создать виртуальную машину
          </Link>
        </div>
        <div className="hero-art">
          <div className="orbit orbit-one"></div>
          <div className="orbit orbit-two"></div>
          <div className="server-card">
            <span className="server-top">
              <i></i>
              <i></i>
              <i></i>
              <b>VM INSTANCE</b>
            </span>
            <span className="server-line long"></span>
            <span className="server-line"></span>
            <span className="server-line short"></span>
            <span className="server-state">
              <i></i> SYSTEM READY
            </span>
          </div>
          <span className="art-chip">⌁ &nbsp; libvirt / QEMU-KVM</span>
        </div>
      </section>

      {error && <div className="message error">{error}</div>}

      <section className="stats">
        <article className="stat-card">
          <span className="stat-icon purple">▣</span>
          <span className="stat-title">Всего заказов</span>
          <strong>{orders?.total ?? '—'}</strong>
          <small>в доступных проектах</small>
        </article>
        <article className="stat-card">
          <span className="stat-icon green">◉</span>
          <span className="stat-title">Активные VM</span>
          <strong>{byState.READY ?? 0}</strong>
          <small>готовы к использованию</small>
        </article>
        <article className="stat-card">
          <span className="stat-icon orange">◷</span>
          <span className="stat-title">В обработке</span>
          <strong>{inProgress}</strong>
          <small>ожидают развертывания</small>
        </article>
        <article className="stat-card">
          <span className="stat-icon blue">⌘</span>
          <span className="stat-title">Конфигурации</span>
          <strong>{flavors.length || '—'}</strong>
          <small>доступны в каталоге</small>
        </article>
      </section>

      <section className="panel">
        <div className="section-heading">
          <div>
            <div className="eyebrow">ПОСЛЕДНИЕ ОПЕРАЦИИ</div>
            <h2>Свежие заказы</h2>
            <p>Состояние обновляется автоматически каждые 5 секунд.</p>
          </div>
          <Link className="button secondary" to="/orders">
            Все заказы
          </Link>
        </div>
        <div className="table-wrap">
          <table>
            <thead>
              <tr>
                <th>ВИРТУАЛЬНАЯ МАШИНА</th>
                <th>ПРОЕКТ</th>
                <th>КОНФИГУРАЦИЯ</th>
                <th>СОСТОЯНИЕ</th>
                <th>СОЗДАНА</th>
              </tr>
            </thead>
            <tbody>
              {(orders?.items ?? []).map((order) => (
                <tr key={order.orderId}>
                  <td>
                    <Link className="vm-name" to={`/orders/${order.orderId}`}>
                      {order.vmName}
                    </Link>
                    <span className="vm-sub">{order.orderId}</span>
                  </td>
                  <td>{order.projectName}</td>
                  <td>{order.flavor}</td>
                  <td>
                    <StatusBadge state={order.state} />
                  </td>
                  <td>{formatDate(order.createdAt)}</td>
                </tr>
              ))}
              {orders && orders.items.length === 0 && (
                <tr>
                  <td colSpan={5} className="empty">
                    Заказов пока нет. Создайте первую виртуальную машину.
                  </td>
                </tr>
              )}
            </tbody>
          </table>
        </div>
      </section>
    </>
  );
}
