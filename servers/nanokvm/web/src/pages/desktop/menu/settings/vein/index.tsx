import { useCallback, useEffect, useRef, useState } from 'react';
import { useAuth } from '@/contexts/auth.ts';
import {
  Alert,
  AutoComplete,
  Badge,
  Button,
  Divider,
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
import type { VeinAccess, VeinConfig } from '@/api/vein.ts';
import { videoModeAtom } from '@/jotai/screen.ts';

const errors: Record<number, string> = {
  [-2]: 'authentication',
  [-3]: 'password',
  [-4]: 'changed',
  [-5]: 'invalidAddress',
  [-6]: 'invalidAccount',
  [-7]: 'listener',
  [-8]: 'usbBusy',
  [-9]: 'audioFailed'
};

export const Vein = () => {
  const { t } = useTranslation('translation', { keyPrefix: 'settings.vein' });
  const { account } = useAuth();
  const [modal, contextHolder] = Modal.useModal();
  const [videoMode, setVideoMode] = useAtom(videoModeAtom);
  const [config, setConfig] = useState<VeinConfig>();
  const [username, setUsername] = useState('');
  const [host, setHost] = useState('');
  const [invitation, setInvitation] = useState('');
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
    setInvitation('');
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
    const hide = () => setInvitation('');
    const timer = window.setTimeout(hide, 120_000);
    document.addEventListener('visibilitychange', hide);
    window.addEventListener('pagehide', hide);
    return () => {
      window.clearTimeout(timer);
      document.removeEventListener('visibilitychange', hide);
      window.removeEventListener('pagehide', hide);
    };
  }, [invitation]);

  const selected = config?.accounts.find((item) => item.user === username);
  const state = config?.state;
  const access = (item: VeinAccess) => `${item.user} · ${t(item.control ? 'control' : 'view')}`;

  async function change(action: 'pair' | 'remove' | 'audio') {
    if (busy || !config || (!selected && action === 'pair')) return;
    const request = Symbol();
    version.current = request;
    setBusy(true);
    setError('');
    try {
      const { revision } = config.state;
      const rsp =
        action === 'audio'
          ? await api.setAudio(revision, !config.audio.enabled)
          : action === 'remove'
            ? await api.unpair(revision)
            : await api.pair(revision, host.trim(), selected!);
      if (request !== version.current) return;
      if (rsp.code !== 0) {
        setError(errors[rsp.code] || 'failed');
        return;
      }
      setConfig({ ...config, state: rsp.data.state, audio: rsp.data.audio ?? config.audio });
      if (action === 'pair') {
        // Release this tab's H.264 encoder without changing its saved preference.
        setVideoMode('mjpeg');
        if (!document.hidden) setInvitation(rsp.data.invitation);
      }
    } catch {
      if (request === version.current) setError('failed');
    } finally {
      if (request === version.current) setBusy(false);
    }
  }

  function confirm(remove: boolean) {
    if (!state?.saved && !remove) {
      void change('pair');
      return;
    }
    modal.confirm({
      title: t(remove ? 'removeTitle' : 'replaceTitle'),
      content: t(remove ? 'removeHint' : 'replaceHint'),
      okText: t(remove ? 'remove' : 'replace'),
      okButtonProps: { danger: true },
      cancelText: t('cancel'),
      onOk: () => change(remove ? 'remove' : 'pair')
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
        <div className="text-base">{t('title')}</div>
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
            {canOpenApp && invitation.startsWith('vein://') && (
              <Button type="primary" onClick={() => window.location.assign(invitation)}>
                {t('openApp')}
              </Button>
            )}
            <div>
              <div className="text-base font-medium">{t(canOpenApp ? 'orScan' : 'scan')}</div>
              <div className="mt-1 text-sm text-neutral-400">{t('open')}</div>
            </div>
            <div className="max-w-full rounded-xl bg-white p-5">
              <QRCode
                value={invitation}
                size={208}
                bordered={false}
                color="#000000"
                bgColor="#ffffff"
                errorLevel="M"
                style={{ maxWidth: '100%', height: 'auto', aspectRatio: '1' }}
              />
            </div>
            <div>
              <div className="font-medium">{state?.active && access(state.active)}</div>
              <div className="mt-1 text-xs text-neutral-400">{host.trim()} · UDP 4900</div>
            </div>
            <div className="max-w-sm text-xs text-neutral-400">{t('private')}</div>
            <Button onClick={() => setInvitation('')}>{t('done')}</Button>
          </div>
        ) : (
          config && (
            <>
              {state?.saved && (
                <div className="flex flex-wrap items-center justify-between gap-3 rounded-lg border border-neutral-700 bg-neutral-800/50 p-4">
                  <div className="space-y-1">
                    <div className="text-xs text-neutral-400">{t('current')}</div>
                    <div>{state.active ? access(state.active) : t('expired')}</div>
                  </div>
                  <Button danger disabled={busy} onClick={() => confirm(true)}>
                    {t('remove')}
                  </Button>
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
                  disabled={!selected || !host.trim()}
                  icon={state?.saved ? <RefreshCwIcon size={15} /> : <QrCodeIcon size={16} />}
                  onClick={() => confirm(false)}
                >
                  {t(state?.saved ? 'replace' : 'generate')}
                </Button>
              </div>
            </>
          )
        )}
      </div>
    </>
  );
};
