import { http } from '@/lib/http.ts';

export type VeinAccess = { user: string; control: boolean };
export type Device = VeinAccess & {
  id: string;
  label: string;
  expires: number;
  lastUsed: number;
  enabled: boolean;
};
export type VeinState = {
  revision: string;
  saved: boolean;
  active?: VeinAccess;
  devices: Device[];
  version: string;
  discoverable: boolean;
  discoveryAvailable: boolean;
};
export type VeinConfig = {
  state: VeinState;
  audio: { enabled: boolean; ready: boolean };
  accounts: VeinAccess[];
  hosts: string[];
  revokeOnLogout: boolean;
};

const path = '/api/vein/pairing';

export function getPairing() {
  return http.get(path);
}

export function pair(revision: string, host: string, account: VeinAccess, label: string, viewOnly: boolean) {
  return http.post(path, { revision, host, ...account, label, viewOnly });
}

export function unpair(revision: string, id?: string) {
  return http.delete(path, { revision, id });
}

export function setDiscovery(revision: string, enabled: boolean) {
  return http.post('/api/vein/discovery', { revision, enabled });
}

export function setAudio(revision: string, enabled: boolean) {
  return http.post('/api/vein/audio', { revision, enabled });
}
