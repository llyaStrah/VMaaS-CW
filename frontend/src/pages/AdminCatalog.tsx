import { useEffect, useState } from 'react';
import { adminApi } from '../api';
import type { AdminFlavor, AdminImage } from '../types';

type Message = { kind: 'success' | 'error'; text: string };

interface ImageDraft {
  providerImageId: string;
  name: string;
  osFamily: string;
  version: string;
}

interface FlavorDraft {
  name: string;
  vcpu: string;
  memoryMb: string;
  diskGb: string;
}

// providerImageId identifies the file and cannot be edited after creation.
type ImageEdit = Omit<ImageDraft, 'providerImageId'>;

const emptyImage: ImageDraft = { providerImageId: '', name: '', osFamily: '', version: '' };
const emptyImageEdit: ImageEdit = { name: '', osFamily: '', version: '' };
const emptyFlavor: FlavorDraft = { name: '', vcpu: '2', memoryMb: '4096', diskGb: '40' };

export function AdminCatalog() {
  const [images, setImages] = useState<AdminImage[]>([]);
  const [flavors, setFlavors] = useState<AdminFlavor[]>([]);
  const [imageDraft, setImageDraft] = useState<ImageDraft>(emptyImage);
  const [flavorDraft, setFlavorDraft] = useState<FlavorDraft>(emptyFlavor);
  const [editingImage, setEditingImage] = useState<AdminImage | null>(null);
  const [editingFlavor, setEditingFlavor] = useState<AdminFlavor | null>(null);
  const [editImageDraft, setEditImageDraft] = useState<ImageEdit>(emptyImageEdit);
  const [editFlavorDraft, setEditFlavorDraft] = useState<FlavorDraft>(emptyFlavor);
  const [message, setMessage] = useState<Message | null>(null);
  const [busy, setBusy] = useState(false);

  const fail = (error: unknown, fallback: string) =>
    setMessage({ kind: 'error', text: error instanceof Error ? error.message : fallback });

  const load = async () => {
    try {
      const [imageResponse, flavorResponse] = await Promise.all([
        adminApi.images(),
        adminApi.flavors(),
      ]);
      setImages(imageResponse.items);
      setFlavors(flavorResponse.items);
    } catch (error) {
      fail(error, 'Не удалось загрузить каталог');
    }
  };

  useEffect(() => {
    void load();
  }, []);

  // Every catalog mutation locks the screen, applies the change, reloads both
  // lists and reports the outcome in one place.
  const perform = async (action: () => Promise<void>, success: string, failure: string) => {
    setBusy(true);
    setMessage(null);
    try {
      await action();
      await load();
      setMessage({ kind: 'success', text: success });
    } catch (error) {
      fail(error, failure);
    } finally {
      setBusy(false);
    }
  };

  const createImage = (event: React.FormEvent) => {
    event.preventDefault();
    return perform(
      async () => {
        await adminApi.createImage({
          providerImageId: imageDraft.providerImageId.trim(),
          name: imageDraft.name.trim(),
          osFamily: imageDraft.osFamily.trim(),
          version: imageDraft.version.trim(),
        });
        setImageDraft(emptyImage);
      },
      'Образ добавлен в каталог.',
      'Не удалось добавить образ',
    );
  };

  const startEditImage = (image: AdminImage) => {
    setEditingImage(image);
    setEditImageDraft({ name: image.name, osFamily: image.osFamily, version: image.version });
  };

  const saveImage = (event: React.FormEvent) => {
    event.preventDefault();
    if (!editingImage) return;
    return perform(
      async () => {
        await adminApi.updateImage(editingImage.id, {
          name: editImageDraft.name.trim(),
          osFamily: editImageDraft.osFamily.trim(),
          version: editImageDraft.version.trim(),
        });
        setEditingImage(null);
      },
      'Образ обновлён.',
      'Не удалось обновить образ',
    );
  };

  const toggleImage = (image: AdminImage) =>
    perform(
      async () => {
        if (image.active) await adminApi.deleteImage(image.id);
        else await adminApi.updateImage(image.id, { active: true });
      },
      image.active ? 'Образ снят с публикации.' : 'Образ снова доступен.',
      'Не удалось изменить образ',
    );

  const createFlavor = (event: React.FormEvent) => {
    event.preventDefault();
    return perform(
      async () => {
        await adminApi.createFlavor({
          name: flavorDraft.name.trim(),
          vcpu: Number(flavorDraft.vcpu),
          memoryMb: Number(flavorDraft.memoryMb),
          diskGb: Number(flavorDraft.diskGb),
        });
        setFlavorDraft(emptyFlavor);
      },
      'Конфигурация добавлена.',
      'Не удалось добавить конфигурацию',
    );
  };

  const startEditFlavor = (flavor: AdminFlavor) => {
    setEditingFlavor(flavor);
    setEditFlavorDraft({
      name: flavor.name,
      vcpu: String(flavor.vcpu),
      memoryMb: String(flavor.memoryMb),
      diskGb: String(flavor.diskGb),
    });
  };

  const saveFlavor = (event: React.FormEvent) => {
    event.preventDefault();
    if (!editingFlavor) return;
    return perform(
      async () => {
        await adminApi.updateFlavor(editingFlavor.id, {
          name: editFlavorDraft.name.trim(),
          vcpu: Number(editFlavorDraft.vcpu),
          memoryMb: Number(editFlavorDraft.memoryMb),
          diskGb: Number(editFlavorDraft.diskGb),
        });
        setEditingFlavor(null);
      },
      'Конфигурация обновлена.',
      'Не удалось обновить конфигурацию',
    );
  };

  const toggleFlavor = (flavor: AdminFlavor) =>
    perform(
      async () => {
        if (flavor.active) await adminApi.deleteFlavor(flavor.id);
        else await adminApi.updateFlavor(flavor.id, { active: true });
      },
      flavor.active ? 'Конфигурация снята с публикации.' : 'Конфигурация снова доступна.',
      'Не удалось изменить конфигурацию',
    );

  return (
    <>
      <section className="panel">
        <div className="section-heading">
          <div>
            <div className="eyebrow">КАТАЛОГ</div>
            <h2>Образы операционных систем</h2>
            <p>
              Локальные qcow2-образы: имя файла из <span className="mono">LIBVIRT_IMAGE_DIR</span>.
              Снятие с публикации скрывает образ из формы заказа.
            </p>
          </div>
        </div>

        <form className="filters" onSubmit={createImage}>
          <label>
            Файл образа (.qcow2)
            <input
              value={imageDraft.providerImageId}
              onChange={(event) =>
                setImageDraft((current) => ({ ...current, providerImageId: event.target.value }))
              }
              required
              maxLength={128}
              placeholder="ubuntu-2404.qcow2"
            />
          </label>
          <label>
            Название
            <input
              value={imageDraft.name}
              onChange={(event) => setImageDraft((current) => ({ ...current, name: event.target.value }))}
              required
              maxLength={120}
              placeholder="Ubuntu 24.04"
            />
          </label>
          <label>
            Семейство ОС
            <input
              value={imageDraft.osFamily}
              onChange={(event) =>
                setImageDraft((current) => ({ ...current, osFamily: event.target.value }))
              }
              required
              maxLength={48}
              placeholder="Ubuntu"
            />
          </label>
          <label>
            Версия
            <input
              value={imageDraft.version}
              onChange={(event) =>
                setImageDraft((current) => ({ ...current, version: event.target.value }))
              }
              required
              maxLength={48}
              placeholder="24.04"
            />
          </label>
          <div className="admin-action">
            <button className="button primary" type="submit" disabled={busy}>
              Добавить образ
            </button>
          </div>
        </form>

        {message && <div className={`message ${message.kind}`}>{message.text}</div>}

        <div className="table-wrap">
          <table>
            <thead>
              <tr>
                <th>ФАЙЛ</th>
                <th>НАЗВАНИЕ</th>
                <th>ОС</th>
                <th>ВЕРСИЯ</th>
                <th>СТАТУС</th>
                <th />
              </tr>
            </thead>
            <tbody>
              {images.map((image) => (
                <tr key={image.id}>
                  <td className="mono">{image.providerImageId}</td>
                  <td>{image.name}</td>
                  <td>{image.osFamily}</td>
                  <td>{image.version}</td>
                  <td>{image.active ? 'Опубликован' : 'Скрыт'}</td>
                  <td className="row-actions">
                    <button className="button secondary" onClick={() => startEditImage(image)}>
                      Изменить
                    </button>
                    <button className="button danger" disabled={busy} onClick={() => void toggleImage(image)}>
                      {image.active ? 'Скрыть' : 'Вернуть'}
                    </button>
                  </td>
                </tr>
              ))}
              {images.length === 0 && (
                <tr>
                  <td colSpan={6} className="empty">
                    Каталог образов пуст.
                  </td>
                </tr>
              )}
            </tbody>
          </table>
        </div>

        {editingImage && (
          <form className="filters" onSubmit={saveImage}>
            <label>
              Название
              <input
                value={editImageDraft.name}
                onChange={(event) =>
                  setEditImageDraft((current) => ({ ...current, name: event.target.value }))
                }
                required
                maxLength={120}
              />
            </label>
            <label>
              Семейство ОС
              <input
                value={editImageDraft.osFamily}
                onChange={(event) =>
                  setEditImageDraft((current) => ({ ...current, osFamily: event.target.value }))
                }
                required
                maxLength={48}
              />
            </label>
            <label>
              Версия
              <input
                value={editImageDraft.version}
                onChange={(event) =>
                  setEditImageDraft((current) => ({ ...current, version: event.target.value }))
                }
                required
                maxLength={48}
              />
            </label>
            <div className="admin-action">
              <button className="button primary" type="submit" disabled={busy}>
                Сохранить
              </button>
              <button
                className="button secondary"
                type="button"
                onClick={() => setEditingImage(null)}
              >
                Отмена
              </button>
            </div>
          </form>
        )}
      </section>

      <section className="panel">
        <div className="section-heading">
          <div>
            <div className="eyebrow">КАТАЛОГ</div>
            <h2>Конфигурации VM</h2>
            <p>Наборы vCPU, памяти и диска, доступные при заказе.</p>
          </div>
        </div>

        <form className="filters" onSubmit={createFlavor}>
          <label>
            Название
            <input
              value={flavorDraft.name}
              onChange={(event) =>
                setFlavorDraft((current) => ({ ...current, name: event.target.value }))
              }
              required
              maxLength={80}
              placeholder="xlarge"
            />
          </label>
          <label>
            vCPU
            <input
              type="number"
              min={1}
              max={256}
              value={flavorDraft.vcpu}
              onChange={(event) =>
                setFlavorDraft((current) => ({ ...current, vcpu: event.target.value }))
              }
              required
            />
          </label>
          <label>
            Память, МБ
            <input
              type="number"
              min={128}
              max={1048576}
              value={flavorDraft.memoryMb}
              onChange={(event) =>
                setFlavorDraft((current) => ({ ...current, memoryMb: event.target.value }))
              }
              required
            />
          </label>
          <label>
            Диск, ГБ
            <input
              type="number"
              min={1}
              max={65536}
              value={flavorDraft.diskGb}
              onChange={(event) =>
                setFlavorDraft((current) => ({ ...current, diskGb: event.target.value }))
              }
              required
            />
          </label>
          <div className="admin-action">
            <button className="button primary" type="submit" disabled={busy}>
              Добавить конфигурацию
            </button>
          </div>
        </form>

        <div className="table-wrap">
          <table>
            <thead>
              <tr>
                <th>НАЗВАНИЕ</th>
                <th>vCPU</th>
                <th>ПАМЯТЬ, МБ</th>
                <th>ДИСК, ГБ</th>
                <th>СТАТУС</th>
                <th />
              </tr>
            </thead>
            <tbody>
              {flavors.map((flavor) => (
                <tr key={flavor.id}>
                  <td>{flavor.name}</td>
                  <td>{flavor.vcpu}</td>
                  <td>{flavor.memoryMb}</td>
                  <td>{flavor.diskGb}</td>
                  <td>{flavor.active ? 'Опубликована' : 'Скрыта'}</td>
                  <td className="row-actions">
                    <button className="button secondary" onClick={() => startEditFlavor(flavor)}>
                      Изменить
                    </button>
                    <button className="button danger" disabled={busy} onClick={() => void toggleFlavor(flavor)}>
                      {flavor.active ? 'Скрыть' : 'Вернуть'}
                    </button>
                  </td>
                </tr>
              ))}
              {flavors.length === 0 && (
                <tr>
                  <td colSpan={6} className="empty">
                    Каталог конфигураций пуст.
                  </td>
                </tr>
              )}
            </tbody>
          </table>
        </div>

        {editingFlavor && (
          <form className="filters" onSubmit={saveFlavor}>
            <label>
              Название
              <input
                value={editFlavorDraft.name}
                onChange={(event) =>
                  setEditFlavorDraft((current) => ({ ...current, name: event.target.value }))
                }
                required
                maxLength={80}
              />
            </label>
            <label>
              vCPU
              <input
                type="number"
                min={1}
                max={256}
                value={editFlavorDraft.vcpu}
                onChange={(event) =>
                  setEditFlavorDraft((current) => ({ ...current, vcpu: event.target.value }))
                }
                required
              />
            </label>
            <label>
              Память, МБ
              <input
                type="number"
                min={128}
                max={1048576}
                value={editFlavorDraft.memoryMb}
                onChange={(event) =>
                  setEditFlavorDraft((current) => ({ ...current, memoryMb: event.target.value }))
                }
                required
              />
            </label>
            <label>
              Диск, ГБ
              <input
                type="number"
                min={1}
                max={65536}
                value={editFlavorDraft.diskGb}
                onChange={(event) =>
                  setEditFlavorDraft((current) => ({ ...current, diskGb: event.target.value }))
                }
                required
              />
            </label>
            <div className="admin-action">
              <button className="button primary" type="submit" disabled={busy}>
                Сохранить
              </button>
              <button
                className="button secondary"
                type="button"
                onClick={() => setEditingFlavor(null)}
              >
                Отмена
              </button>
            </div>
          </form>
        )}
      </section>
    </>
  );
}
