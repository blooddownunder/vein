import { useCallback, useEffect, useRef, useState } from 'react';
import { useAuth } from '@/contexts/auth.ts';
import {
  Alert,
  AutoComplete,
  Badge,
  Button,
  Divider,
  Input,
  Modal,
  QRCode,
  Select,
  Spin,
  Switch
} from 'antd';
import { useAtom } from 'jotai';
import { QrCodeIcon, RefreshCwIcon } from 'lucide-react';
import { useTranslation } from 'react-i18next';

import * as api from '@/api/vein.ts';
import type { Device, VeinAccess, VeinConfig } from '@/api/vein.ts';
import { videoModeAtom } from '@/jotai/screen.ts';

const errors: Record<number, string> = {
  [-2]: 'authentication',
  [-3]: 'password',
  [-4]: 'changed',
  [-5]: 'invalidAddress',
  [-6]: 'invalidAccount',
  [-7]: 'listener',
  [-8]: 'usbBusy',
  [-9]: 'audioFailed',
  [-10]: 'invalidDevice',
  [-11]: 'full',
  [-12]: 'needMdns'
};

export const Vein = () => {
  const { t } = useTranslation('translation', { keyPrefix: 'settings.vein' });
  const { account } = useAuth();
  const [modal, contextHolder] = Modal.useModal();
  const [videoMode, setVideoMode] = useAtom(videoModeAtom);
  const [config, setConfig] = useState<VeinConfig>();
  const [username, setUsername] = useState('');
  const [host, setHost] = useState('');
  const [label, setLabel] = useState('');
  const [viewOnly, setViewOnly] = useState(false);
  const [invitation, setInvitation] = useState<{ link: string; device: Device }>();
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');
  const version = useRef<symbol>();
  const heading = useRef<HTMLDivElement>(null);
  const canOpenApp = /iPhone|iPad|iPod/.test(navigator.userAgent);

  const load = useCallback(async () => {
    const request = Symbol();
    version.current = request;
    setBusy(true);
    setError('');
    setConfig(undefined);
    setInvitation(undefined);
    try {
      const rsp = await api.getPairing();
      if (request !== version.current) return;
      if (rsp.code !== 0) {
        setError(errors[rsp.code] || 'failed');
        return;
      }
      const data: VeinConfig = rsp.data;
      setConfig(data);
      setUsername(data.state.active?.user ?? account.username);
      setHost(data.hosts[0] ?? '');
    } catch {
      if (request === version.current) setError('failed');
    } finally {
      if (request === version.current) setBusy(false);
    }
  }, [account.username]);

  useEffect(() => {
    void load();
    return () => {
      version.current = undefined;
    };
  }, [load]);

  useEffect(() => {
    // The submit button can be below the fold on a phone.
    heading.current?.scrollIntoView({ block: 'start' });
  }, [invitation, error]);

  // Never save the invitation in browser storage or fetch an existing key.
  useEffect(() => {
    if (!invitation) return;
    const generation = version.current;
    let closed = false;
    let next: number;
    const hide = () => {
      closed = true;
      setInvitation(undefined);
    };
    // Remove the code as soon as this particular invitation has been used or
    // revoked. The board owns the expiry clock, which can differ from the PC's.
    async function check(id: string) {
      try {
        const rsp = await api.getPairing();
        if (closed || generation !== version.current) return;
        if (rsp.code !== 0) {
          hide();
          setError(errors[rsp.code] || 'failed');
          return;
        }
        const data: VeinConfig = rsp.data;
        const current = data.state.devices.find((item) => item.id === id);
        if (!current?.expires || !current.enabled) {
          hide();
          setLabel('');
          setConfig(data);
          return;
        }
      } catch {
        // Keep the local expiry in force during a brief network outage.
      }
      if (!closed && generation === version.current) next = window.setTimeout(() => check(id), 3000);
    }
    next = window.setTimeout(() => check(invitation.device.id), 3000);
    const timer = window.setTimeout(() => { hide(); void load(); }, 300_000);
    document.addEventListener('visibilitychange', hide);
    window.addEventListener('pagehide', hide);
    return () => {
      closed = true;
      window.clearTimeout(next);
      window.clearTimeout(timer);
      document.removeEventListener('visibilitychange', hide);
      window.removeEventListener('pagehide', hide);
    };
  }, [invitation, load]);

  const selected = config?.accounts.find((item) => item.user === username);
  const state = config?.state;
  const access = (item: VeinAccess) => `${item.user} · ${t(item.control ? 'control' : 'view')}`;

  async function change(action: 'pair' | 'remove' | 'audio' | 'discovery', id?: string) {
    if (busy || !config || (!selected && action === 'pair')) return;
    const request = Symbol();
    version.current = request;
    setBusy(true);
    setError('');
    try {
      const { revision } = config.state;
      const rsp =
        action === 'discovery'
          ? await api.setDiscovery(revision, !config.state.discoverable)
          : action === 'audio'
            ? await api.setAudio(revision, !config.audio.enabled)
            : action === 'remove'
              ? await api.unpair(revision, id)
              : await api.pair(revision, host.trim(), selected!, label.trim(), viewOnly);
      if (request !== version.current) return;
      if (rsp.code !== 0) {
        setError(errors[rsp.code] || 'failed');
        return;
      }
      setConfig({ ...config, state: rsp.data.state, audio: rsp.data.audio ?? config.audio });
      if (action === 'pair') {
        // Release this tab's H.264 encoder without changing its saved preference.
        setVideoMode('mjpeg');
        const device = (rsp.data.state.devices as Device[]).find((item) => item.id === rsp.data.deviceId);
        if (!device?.expires || !device.enabled) {
          setError('changed');
        } else if (!document.hidden) {
          setInvitation({ link: rsp.data.invitation, device });
        }
      }
    } catch {
      if (request === version.current) setError('failed');
    } finally {
      if (request === version.current) setBusy(false);
    }
  }

  function confirmRemove(device?: Device) {
    modal.confirm({
      title: device ? `${t('remove')} · ${device.label}` : t('removeTitle'),
      content: t(device ? 'removeOne' : 'removeHint'),
      okText: t('remove'),
      okButtonProps: { danger: true },
      cancelText: t('cancel'),
      onOk: () => change('remove', device?.id)
    });
  }

  function confirmAudio(enabled: boolean) {
    modal.confirm({
      title: t(enabled ? 'enableAudio' : 'disableAudio'),
      content: t('audioConfirm'),
      okText: t(enabled ? 'enableAudio' : 'disableAudio'),
      cancelText: t('cancel'),
      onOk: () => change('audio')
    });
  }

  return (
    <>
      {contextHolder}
      <div ref={heading} className="flex scroll-mt-14 flex-wrap items-center justify-between gap-2">
        <div className="text-base">
          {t('title')} {state?.version}{' '}
          <a className="text-xs underline" href="https://github.com/blooddownunder/vein/releases/latest"
            target="_blank" rel="noreferrer">{t('updates')}</a>
        </div>
        {state && (
          <Badge
            status={state.active ? 'success' : state.saved ? 'warning' : 'default'}
            text={t(state.active ? 'enabled' : state.saved ? 'inactive' : 'off')}
          />
        )}
      </div>
      <Divider className="opacity-50" />
      <div className="flex flex-col gap-5 pb-8">
        {busy && !config && <Spin />}
        {error && (
          <Alert
            type="error"
            message={t(error)}
            action={
              <Button size="small" onClick={load}>
                {t('refresh')}
              </Button>
            }
          />
        )}
        {invitation ? (
          <div className="flex flex-col items-center gap-4 text-center">
            {canOpenApp && invitation.link.startsWith('vein://') && (
              <Button type="primary" onClick={() => window.location.assign(invitation.link)}>
                {t('openApp')}
              </Button>
            )}
            <div>
              <div className="text-base font-medium">{t(canOpenApp ? 'orScan' : 'scan')}</div>
              <div className="mt-1 text-sm text-neutral-400">{t('open')}</div>
            </div>
            <div className="max-w-full rounded-xl bg-white p-5">
              <QRCode
                value={invitation.link}
                size={208}
                bordered={false}
                color="#000000"
                bgColor="#ffffff"
                errorLevel="M"
                style={{ maxWidth: '100%', height: 'auto', aspectRatio: '1' }}
              />
            </div>
            <div>
              <div className="break-words font-medium">{invitation.device.label} · {access(invitation.device)}</div>
              <div className="mt-1 text-xs text-neutral-400">{host.trim()} · UDP 4900</div>
            </div>
            <div className="max-w-sm text-xs text-neutral-400">{t('private')}</div>
            <details className="w-full max-w-sm">
              <summary className="cursor-pointer">{t('copy')}</summary>
              <Input readOnly value={invitation.link} onFocus={(e) => e.target.select()} aria-label={t('copy')} />
            </details>
            <Button onClick={() => { setLabel(''); void load(); }}>{t('done')}</Button>
          </div>
        ) : (
          config && (
            <>
              {state?.saved && (
                <div className="space-y-3 rounded-lg border border-neutral-700 bg-neutral-800/50 p-4">
                  <div className="flex items-center justify-between gap-3">
                    <span>{t('current')} · {state.devices.length}/32</span>
                    <Button icon={<RefreshCwIcon size={14} />} aria-label={t('refresh')} onClick={load} disabled={busy} />
                  </div>
                  {state.devices.map((item) => (
                    <div className="flex flex-wrap items-center justify-between gap-3" key={item.id}>
                      <div className="max-w-full break-words">
                        <div>{item.label} · {access(item)}</div>
                        <div className="text-xs text-neutral-400">
                          {!item.enabled ? t('inactive') : item.expires
                            ? `${t('pending')} ${new Date(item.expires * 1000).toLocaleTimeString()}`
                            : item.lastUsed ? `${t('lastUsed')} ${new Date(item.lastUsed * 1000).toLocaleString()}` : t('enabled')}
                        </div>
                      </div>
                      <Button danger disabled={busy} onClick={() => confirmRemove(item)}>{t('remove')}</Button>
                    </div>
                  ))}
                  {state.devices.length === 0 && <div>{t('expired')}</div>}
                  <Button danger type="text" disabled={busy} onClick={() => confirmRemove()}>{t('removeAll')}</Button>
                </div>
              )}
              {state?.saved && (
                <div>
                  <div className="flex items-center justify-between gap-3">
                    <label htmlFor="vein-discovery">{t('discovery')}</label>
                    <Switch id="vein-discovery" checked={state.discoverable}
                      disabled={busy || (!state.discoverable && (!state.discoveryAvailable || !state.active))}
                      onChange={() => change('discovery')} />
                  </div>
                  {!state.discoveryAvailable && <div className="text-xs text-neutral-400">{t('needMdns')}</div>}
                </div>
              )}
              <div className="space-y-2">
                <div className="flex items-center justify-between gap-3">
                  <label htmlFor="vein-audio">{t('audio')}</label>
                  <Switch
                    id="vein-audio"
                    aria-label={t('audio')}
                    checked={config.audio.enabled}
                    disabled={busy}
                    onChange={confirmAudio}
                  />
                </div>
                <div className="text-xs text-neutral-400">{t('audioHint')}</div>
                {config.audio.enabled && !config.audio.ready && (
                  <Alert type="warning" showIcon message={t('audioUnavailable')} />
                )}
              </div>
              <div className="text-neutral-300">{t('intro')}</div>
              <div className="space-y-2">
                <label htmlFor="vein-device">{t('device')}</label>
                <Input id="vein-device" autoComplete="off" maxLength={63} value={label}
                  disabled={busy} onChange={(e) => setLabel(e.target.value)} />
              </div>
              <div className="grid gap-4 md:grid-cols-2">
                <div className="min-w-0 space-y-2">
                  <label htmlFor="vein-account">{t('account')}</label>
                  <Select
                    id="vein-account"
                    className="w-full"
                    disabled={busy}
                    value={selected?.user}
                    onChange={setUsername}
                    options={config.accounts.map((item) => ({
                      value: item.user,
                      label: access(item)
                    }))}
                  />
                </div>
                <div className="min-w-0 space-y-2">
                  <label htmlFor="vein-host">{t('address')}</label>
                  <AutoComplete
                    id="vein-host"
                    className="w-full"
                    disabled={busy}
                    value={host}
                    onChange={setHost}
                    placeholder="192.168.1.50"
                    options={config.hosts.map((value) => ({ value }))}
                  />
                </div>
              </div>
              <div className="flex items-center justify-between gap-3">
                <label htmlFor="vein-view">{t('view')}</label>
                <Switch id="vein-view" checked={viewOnly || !selected?.control}
                  disabled={busy || !selected?.control} onChange={setViewOnly} />
              </div>
              {config.revokeOnLogout && username === account.username && (
                <div className="text-xs text-neutral-400">{t('logout')}</div>
              )}
              {window.location.protocol !== 'https:' && (
                <Alert type="warning" showIcon message={t('http')} />
              )}
              <div className="space-y-2 text-xs text-neutral-400">
                <div>{t(videoMode === 'mjpeg' ? 'otherTabs' : 'switchHint')}</div>
                {videoMode !== 'mjpeg' && state?.active && (
                  <Button size="small" onClick={() => setVideoMode('mjpeg')}>
                    {t('switch')}
                  </Button>
                )}
              </div>
              <div>
                <Button
                  type="primary"
                  loading={busy}
                  disabled={!selected || !host.trim() || !label.trim()}
                  icon={<QrCodeIcon size={16} />}
                  onClick={() => change('pair')}
                >
                  {t('generate')}
                </Button>
              </div>
            </>
          )
        )}
      </div>
    </>
  );
};
