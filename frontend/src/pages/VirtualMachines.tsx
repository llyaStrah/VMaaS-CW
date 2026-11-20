import { useEffect, useState } from 'react';
import { Link } from 'react-router-dom';
import { request } from '../api';
import { StatusBadge } from '../components/StatusBadge';
import type { VirtualMachine } from '../types';

const formatDate = (value: string) =>
  value
    ? new Date(value).toLocaleString('ru-RU', {
        day: '2-digit',
        month: 'short',
        hour: '2-digit',
        minute: '2-digit',
      })
    : '—';

export function VirtualMachines() {
  const [items, setItems] = useState<VirtualMachine[]>([]);
  const [error, setError] = useState('');

  useEffect(() => {
    let active = true;
    const load = async () => {
      try {
        const response = await request<{ items: VirtualMachine[] }>('/api/v1/vms?pageSize=100');
        if (active) {
          setItems(response.items);
          setError('');
        }
      } catch (failure) {
        if (active) setError(failure instanceof Error ? failure.message : 'Не удалось загрузить VM');
      }
    };
    void load();
    const timer = window.setInterval(load, 7000);
    return () => {
      active = false;
      window.clearInterval(timer);
    };
  }, []);

  return (
    <section className="panel">
      <div className="section-heading">
        <div>
          <div className="eyebrow">ИНВЕНТАРЬ</div>
          <h2>Виртуальные машины</h2>
          <p>Только разрешенные проекты. Состояние сверяется с провайдером фоновым worker.</p>
        </div>
      </div>

      {error && <div className="message error">{error}</div>}

      <div className="table-wrap">
        <table>
          <thead>
            <tr>
              <th>ИМЯ</th>
              <th>ПРОЕКТ</th>
              <th>СОСТОЯНИЕ VM</th>
              <th>ЗАКАЗ</th>
              <th>IP</th>
              <th>ПРОВАЙДЕР</th>
              <th>СОЗДАНА</th>
              <th></th>
            </tr>
          </thead>
          <tbody>
            {items.map((vm) => (
              <tr key={vm.id}>
                <td>
                  <span className="vm-name">{vm.name}</span>
                </td>
                <td>{vm.projectName}</td>
                <td>
                  <StatusBadge state={vm.state} />
                </td>
                <td>
                  <StatusBadge state={vm.orderState} />
                </td>
                <td>{vm.privateIp || '—'}</td>
                <td className="mono">{vm.providerVmId || '—'}</td>
                <td>{formatDate(vm.createdAt)}</td>
                <td>
                  <Link className="details-link" to={`/vms/${vm.orderId}`}>
                    Карточка
                  </Link>
                </td>
              </tr>
            ))}
            {items.length === 0 && (
              <tr>
                <td colSpan={8} className="empty">
                  Виртуальных машин пока нет.
                </td>
              </tr>
            )}
          </tbody>
        </table>
      </div>
    </section>
  );
}
