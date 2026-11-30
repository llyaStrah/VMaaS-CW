export interface User {
  id: string;
  email: string;
  displayName: string;
  roles: string[];
}

export interface Session {
  accessToken: string;
  refreshToken: string;
  tokenType: string;
  expiresIn: number;
  user?: User;
}

export interface Project {
  id: number;
  name: string;
  role: string;
}

export interface Image {
  id: number;
  providerImageId: string;
  name: string;
  osFamily: string;
  version: string;
}

export interface Flavor {
  id: number;
  name: string;
  vcpu: number;
  memoryMb: number;
  diskGb: number;
}

export type OrderState =
  | 'PENDING'
  | 'PROVISIONING'
  | 'READY'
  | 'FAILED'
  | 'DELETING'
  | 'DELETED'
  | 'CANCELLED'
  | 'STARTING'
  | 'STOPPING'
  | 'STOPPED';

export interface OrderSummary {
  orderId: string;
  vmName: string;
  state: OrderState;
  createdAt: string;
  flavor: string;
  image: string;
  correlationId: string;
  projectId: number;
  projectName: string;
}

export interface OrderPage {
  items: OrderSummary[];
  page: number;
  pageSize: number;
  total: number;
  summary?: { byState: Record<string, number> };
}

export interface OrderDetail {
  orderId: string;
  state: OrderState;
  vmName: string;
  createdAt: string;
  updatedAt: string;
  flavor: { name: string; vcpu: number; memoryMb: number; diskGb: number };
  image: string;
  providerVmId: string;
  privateIp: string;
  projectId: number;
  projectName: string;
  correlationId: string;
  failureCode: string;
}

export interface OrderEvent {
  fromState: string;
  toState: string;
  eventType: string;
  details: Record<string, unknown>;
  occurredAt: string;
}

export interface MetricSample {
  metricName: string;
  value: number;
  unit: string;
  observedAt: string;
  source: 'prometheus' | 'synthetic' | 'unknown';
}

export interface VirtualMachine {
  id: number;
  orderId: string;
  name: string;
  state: string;
  orderState: OrderState;
  privateIp: string;
  providerVmId: string;
  createdAt: string;
  projectId: number;
  projectName: string;
}

export interface Quota {
  resource: string;
  limit: number;
  used: number;
  available: number;
}

export interface AuditEntry {
  id: number;
  action: string;
  objectType: string;
  objectId: string;
  correlationId: string;
  occurredAt: string;
  details: Record<string, unknown>;
  actor: string;
  projectName: string;
}

export interface Paged<T> {
  items: T[];
  page: number;
  pageSize: number;
  total: number;
}

export interface AdminProject {
  id: number;
  name: string;
  status: 'ACTIVE' | 'SUSPENDED' | 'ARCHIVED';
  createdAt: string;
  members: number;
  orders: number;
  ownerEmail: string;
}

export interface ProjectMember {
  userId: string;
  email: string;
  displayName: string;
  role: 'OWNER' | 'MEMBER' | 'VIEWER';
  joinedAt: string;
}

export interface UserSummary {
  id: string;
  email: string;
  displayName: string;
  status: string;
  roles: string[];
}

export interface GlobalRole {
  code: string;
  name: string;
}

export interface AdminImage extends Image {
  active: boolean;
}

export interface AdminFlavor extends Flavor {
  active: boolean;
}
