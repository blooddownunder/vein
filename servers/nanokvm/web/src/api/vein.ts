import { http } from '@/lib/http.ts';

export type VeinAccess = { user: string; control: boolean };
export type VeinState = { revision: string; saved: boolean; active?: VeinAccess };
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

export function pair(revision: string, host: string, account: VeinAccess) {
  return http.post(path, { revision, host, ...account });
}

export function unpair(revision: string) {
  return http.delete(path, { revision });
}

export function setAudio(revision: string, enabled: boolean) {
  return http.post('/api/vein/audio', { revision, enabled });
}
