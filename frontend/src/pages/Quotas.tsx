import { useEffect, useState } from 'react';
import { request } from '../api';
import type { Project, Quota } from '../types';

const titles: Record<string, string> = {
  VCPU: 'vCPU',
  MEMORY_MB: 'Память, МБ',
  DISK_GB: 'Диск, ГБ',
  INSTANCE: 'Экземпляры',
};

export function Quotas() {
  const [projects, setProjects] = useState<Project[]>([]);
  const [projectId, setProjectId] = useState('');
  const [quotas, setQuotas] = useState<Quota[]>([]);
  const [error, setError] = useState('');

  useEffect(() => {
    request<{ items: Project[] }>('/api/v1/projects')
      .then((response) => {
        setProjects(response.items);
        setProjectId((current) => current || String(response.items[0]?.id ?? ''));
      })
      .catch((failure) =>
        setError(failure instanceof Error ? failure.message : 'Не удалось загрузить проекты'),
      );
  }, []);

  useEffect(() => {
    if (!projectId) return;
    let active = true;
    const load = () =>
      request<{ items: Quota[] }>(`/api/v1/projects/${projectId}/quotas`)
        .then((response) => {
          if (active) setQuotas(response.items);
        })
        .catch((failure) => {
          if (active) setError(failure instanceof Error ? failure.message : 'Не удалось загрузить квоты');
        });
    void load();
    const timer = window.setInterval(load, 8000);
    return () => {
      active = false;
      window.clearInterval(timer);
    };
  }, [projectId]);

  return (
    <section className="panel">
      <div className="section-heading">
        <div>
          <div className="eyebrow">РЕСУРСЫ ПРОЕКТА</div>
          <h2>Квоты и потребление</h2>
          <p>Учитываются активные и зарезервированные ресурсы (HELD и COMMITTED).</p>
        </div>
        <label>
          Проект
          <select value={projectId} onChange={(event) => setProjectId(event.target.value)}>
            {projects.map((project) => (
              <option key={project.id} value={project.id}>
                {project.name}
              </option>
            ))}
          </select>
        </label>
      </div>

      {error && <div className="message error">{error}</div>}

      <div className="quota-grid wide">
        {quotas.map((quota) => {
          const ratio = quota.limit > 0 ? Math.min(1, quota.used / quota.limit) : 0;
          return (
            <div className="quota-card" key={quota.resource}>
              <span className="quota-name">{titles[quota.resource] ?? quota.resource}</span>
              <strong>
                {quota.used} <small>/ {quota.limit}</small>
              </strong>
              <div className={`quota-bar ${ratio > 0.85 ? 'critical' : ''}`}>
                <i style={{ width: `${ratio * 100}%` }} />
              </div>
              <span className="quota-left">Доступно: {quota.available}</span>
            </div>
          );
        })}
        {quotas.length === 0 && <p>Для выбранного проекта лимиты не заданы.</p>}
      </div>
    </section>
  );
}
