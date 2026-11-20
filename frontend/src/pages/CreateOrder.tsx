import { useEffect, useMemo, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import { request } from '../api';
import type { Flavor, Image, Project, Quota } from '../types';

export function CreateOrder() {
  const navigate = useNavigate();
  const [projects, setProjects] = useState<Project[]>([]);
  const [images, setImages] = useState<Image[]>([]);
  const [flavors, setFlavors] = useState<Flavor[]>([]);
  const [quotas, setQuotas] = useState<Quota[]>([]);
  const [projectId, setProjectId] = useState('');
  const [imageId, setImageId] = useState('');
  const [flavorId, setFlavorId] = useState('');
  const [vmName, setVmName] = useState('');
  const [message, setMessage] = useState<{ kind: 'success' | 'error'; text: string } | null>(null);
  const [busy, setBusy] = useState(false);

  useEffect(() => {
    void (async () => {
      try {
        const [projectList, imageList, flavorList] = await Promise.all([
          request<{ items: Project[] }>('/api/v1/projects'),
          request<{ items: Image[] }>('/api/v1/catalog/images'),
          request<{ items: Flavor[] }>('/api/v1/catalog/flavors'),
        ]);
        setProjects(projectList.items);
        setImages(imageList.items);
        setFlavors(flavorList.items);
        setProjectId((current) => current || String(projectList.items[0]?.id ?? ''));
        setImageId((current) => current || String(imageList.items[0]?.id ?? ''));
        setFlavorId((current) => current || String(flavorList.items[0]?.id ?? ''));
      } catch (error) {
        setMessage({
          kind: 'error',
          text: error instanceof Error ? error.message : 'Не удалось загрузить каталог',
        });
      }
    })();
  }, []);

  useEffect(() => {
    if (!projectId) return;
    request<{ items: Quota[] }>(`/api/v1/projects/${projectId}/quotas`)
      .then((response) => setQuotas(response.items))
      .catch(() => setQuotas([]));
  }, [projectId]);

  const selectedFlavor = useMemo(
    () => flavors.find((flavor) => String(flavor.id) === flavorId),
    [flavors, flavorId],
  );

  const submit = async (event: React.FormEvent) => {
    event.preventDefault();
    if (!projectId) return;
    setBusy(true);
    setMessage(null);
    try {
      const result = await request<{ orderId: string }>(`/api/v1/projects/${projectId}/orders`, {
        method: 'POST',
        idempotencyKey: crypto.randomUUID(),
        body: {
          imageId: Number(imageId),
          flavorId: Number(flavorId),
          vmName: vmName.trim(),
        },
      });
      setVmName('');
      setMessage({
        kind: 'success',
        text: `Заказ ${result.orderId} принят: развертывание выполняется асинхронно.`,
      });
      navigate(`/orders/${result.orderId}`);
    } catch (error) {
      setMessage({
        kind: 'error',
        text: error instanceof Error ? error.message : 'Не удалось создать заказ',
      });
    } finally {
      setBusy(false);
    }
  };

  return (
    <section className="panel create-panel">
      <div className="section-heading">
        <div>
          <div className="eyebrow">НОВЫЙ РЕСУРС</div>
          <h2>Создать виртуальную машину</h2>
          <p>Выберите проект, локальный образ системы и конфигурацию ресурсов.</p>
        </div>
        <span className="step-pill">
          <span>1</span> ПАРАМЕТРЫ VM
        </span>
      </div>

      <form onSubmit={submit}>
        <div className="form-grid">
          <label>
            Название VM
            <input
              value={vmName}
              onChange={(event) => setVmName(event.target.value)}
              required
              maxLength={63}
              placeholder="например, web-server-01"
            />
          </label>
          <label>
            Проект
            <select value={projectId} onChange={(event) => setProjectId(event.target.value)} required>
              {projects.map((project) => (
                <option key={project.id} value={project.id}>
                  {project.name} · {project.role}
                </option>
              ))}
            </select>
          </label>
          <label>
            Образ операционной системы
            <select value={imageId} onChange={(event) => setImageId(event.target.value)} required>
              {images.map((image) => (
                <option key={image.id} value={image.id}>
                  {image.name} · {image.osFamily} {image.version}
                </option>
              ))}
            </select>
          </label>
          <label>
            Конфигурация
            <select value={flavorId} onChange={(event) => setFlavorId(event.target.value)} required>
              {flavors.map((flavor) => (
                <option key={flavor.id} value={flavor.id}>
                  {flavor.name} — {flavor.vcpu} vCPU · {Math.round(flavor.memoryMb / 1024)} ГБ RAM ·{' '}
                  {flavor.diskGb} ГБ
                </option>
              ))}
            </select>
          </label>
        </div>

        <div className="flavor-preview">
          {selectedFlavor && (
            <>
              <span className="spec-chip">
                CPU <b>{selectedFlavor.vcpu} vCPU</b>
              </span>
              <span className="spec-chip">
                Память <b>{Math.round(selectedFlavor.memoryMb / 1024)} ГБ RAM</b>
              </span>
              <span className="spec-chip">
                Диск <b>{selectedFlavor.diskGb} ГБ</b>
              </span>
            </>
          )}
        </div>

        {quotas.length > 0 && (
          <div className="quota-grid">
            {quotas.map((quota) => {
              const ratio = quota.limit > 0 ? Math.min(1, quota.used / quota.limit) : 0;
              return (
                <div className="quota" key={quota.resource}>
                  <span>
                    {quota.resource}
                    <b>
                      {quota.used} / {quota.limit}
                    </b>
                  </span>
                  <div className="quota-bar">
                    <i style={{ width: `${ratio * 100}%` }} />
                  </div>
                </div>
              );
            })}
          </div>
        )}

        <div className="form-bottom">
          <span className="secure-note">⌑ &nbsp; Ресурсы выделяются после проверки квот</span>
          <button className="button primary" type="submit" disabled={busy}>
            {busy ? 'Отправляем…' : 'Заказать VM'}
          </button>
        </div>
      </form>

      {message && <div className={`message ${message.kind}`}>{message.text}</div>}
    </section>
  );
}
