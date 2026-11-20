interface SparklineProps {
  values: number[];
  label: string;
  unit: string;
}

export function Sparkline({ values, label, unit }: SparklineProps) {
  if (values.length === 0) {
    return (
      <div className="chart">
        <span className="chart-title">{label}</span>
        <span className="chart-empty">Нет данных за выбранный период</span>
      </div>
    );
  }

  const width = 320;
  const height = 96;
  const padding = 6;
  const minimum = Math.min(...values);
  const maximum = Math.max(...values);
  const span = maximum - minimum || 1;
  const step = values.length > 1 ? (width - padding * 2) / (values.length - 1) : 0;
  const points = values
    .map((value, index) => {
      const x = padding + index * step;
      const y = height - padding - ((value - minimum) / span) * (height - padding * 2);
      return `${x.toFixed(1)},${y.toFixed(1)}`;
    })
    .join(' ');
  const latest = values[values.length - 1];

  return (
    <div className="chart">
      <span className="chart-title">
        {label}
        <b>
          {latest.toFixed(2)} {unit}
        </b>
      </span>
      <svg viewBox={`0 0 ${width} ${height}`} role="img" aria-label={label}>
        <polyline points={points} fill="none" stroke="currentColor" strokeWidth="2" />
      </svg>
      <span className="chart-range">
        мин {minimum.toFixed(2)} · макс {maximum.toFixed(2)} · точек {values.length}
      </span>
    </div>
  );
}
