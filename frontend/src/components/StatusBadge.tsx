const labels: Record<string, string> = {
  PENDING: 'Ожидает',
  PROVISIONING: 'Развертывается',
  READY: 'Готова',
  FAILED: 'Ошибка',
  DELETING: 'Удаляется',
  DELETED: 'Удалена',
  CANCELLED: 'Отменена',
  STARTING: 'Запускается',
  STOPPING: 'Останавливается',
  STOPPED: 'Остановлена',
  ACTIVE: 'Активна',
  ERROR: 'Ошибка',
};

export function StatusBadge({ state }: { state: string }) {
  return (
    <span className={`status ${state.toLowerCase()}`}>
      {labels[state] ?? state}
    </span>
  );
}

export function stateLabel(state: string): string {
  return labels[state] ?? state;
}
