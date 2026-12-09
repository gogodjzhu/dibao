import { useEffect, useMemo, useState } from 'react';
import {
  App as AntApp,
  Alert,
  Button,
  Card,
  Col,
  Collapse,
  Empty,
  Form,
  InputNumber,
  Popconfirm,
  Row,
  Select,
  Space,
  Statistic,
  Switch,
  Tag,
  Typography,
} from 'antd';
import { ReloadOutlined, FieldTimeOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import {
  Bar,
  BarChart,
  CartesianGrid,
  Legend,
  ResponsiveContainer,
  Tooltip,
  XAxis,
  YAxis,
} from 'recharts';
import { api, ApiError } from '../api';
import type { Device, PomodoroOverview, PomodoroSettings } from '../types';

const { Text, Paragraph } = Typography;

function errorText(err: unknown, fallback: string) {
  return err instanceof ApiError ? err.message : fallback;
}

function fmtDuration(totalSeconds: number) {
  const minutes = Math.floor(totalSeconds / 60);
  if (minutes < 60) return `${minutes} 分钟`;
  return `${Math.floor(minutes / 60)} 小时 ${minutes % 60} 分`;
}

function fmtStreak(totalSeconds: number) {
  const minutes = Math.floor(totalSeconds / 60);
  const seconds = totalSeconds % 60;
  if (minutes >= 60) return `${Math.floor(minutes / 60)}:${String(minutes % 60).padStart(2, '0')}:${String(seconds).padStart(2, '0')}`;
  return `${String(minutes).padStart(2, '0')}:${String(seconds).padStart(2, '0')}`;
}

export function FocusPage() {
  const { message } = AntApp.useApp();
  const [devices, setDevices] = useState<Device[]>([]);
  const [deviceId, setDeviceId] = useState<number | null>(null);
  const [overview, setOverview] = useState<PomodoroOverview | null>(null);
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);
  const [startingEnroll, setStartingEnroll] = useState(false);
  const [error, setError] = useState('');
  const [form] = Form.useForm<PomodoroSettings>();

  async function loadDevices() {
    try {
      const data = await api.devices();
      setDevices(data.devices);
      setDeviceId((current) => current ?? data.devices[0]?.id ?? null);
      setError('');
    } catch (err) {
      setError(errorText(err, '加载设备失败'));
    }
  }

  async function loadOverview(id: number, quiet = false) {
    if (!quiet) setLoading(true);
    try {
      const data = await api.devicePomodoro(id);
      setOverview(data);
      if (!quiet) form.setFieldsValue(data.settings);
      setError('');
    } catch (err) {
      setError(errorText(err, '加载专注数据失败'));
    } finally {
      if (!quiet) setLoading(false);
    }
  }

  useEffect(() => {
    void loadDevices();
  }, []);

  useEffect(() => {
    if (deviceId) void loadOverview(deviceId);
  }, [deviceId]);

  useEffect(() => {
    if (!deviceId) return undefined;
    const timer = window.setInterval(() => {
      void loadOverview(deviceId, true);
    }, 5000);
    return () => window.clearInterval(timer);
  }, [deviceId]);

  const weekData = useMemo(() => (overview?.stats.week ?? []).map((day) => ({
    date: dayjs(day.date).format('MM-DD'),
    在场: Math.round(day.present_seconds / 60),
    离开: Math.round(day.absent_seconds / 60),
  })), [overview]);

  async function saveSettings(values: PomodoroSettings) {
    if (!deviceId) return;
    setSaving(true);
    try {
      const data = await api.updateDevicePomodoro(deviceId, values);
      setOverview(data);
      message.success('专注配置已保存');
    } catch (err) {
      message.error(errorText(err, '保存失败'));
    } finally {
      setSaving(false);
    }
  }

  async function startEnroll() {
    if (!deviceId) return;
    setStartingEnroll(true);
    try {
      await api.startPomodoroEnroll(deviceId);
      message.success('已下发配对命令，设备约 1 分钟内自动进入配对窗口');
      await loadOverview(deviceId, true);
    } catch (err) {
      message.error(errorText(err, '配对命令下发失败'));
    } finally {
      setStartingEnroll(false);
    }
  }

  if (!loading && devices.length === 0) {
    return (
      <Card>
        <Empty description="还没有绑定设备" />
      </Card>
    );
  }

  const state = overview?.state;
  const pairing = overview?.pairing;
  const statusTag = !state
    ? <Tag>无数据</Tag>
    : state.online
      ? (state.status === 'present'
        ? <Tag color="green" icon={<FieldTimeOutlined />}>在场 · 已连续 {fmtStreak(state.current_streak_seconds)}</Tag>
        : <Tag color="blue">离开</Tag>)
      : <Tag color="orange">设备离线</Tag>;

  return (
    <Space direction="vertical" size="middle" style={{ width: '100%' }}>
      {error && <Alert type="error" showIcon message={error} />}
      <Card
        title="专注"
        extra={
          <Space>
            <Select
              style={{ minWidth: 180 }}
              placeholder="选择设备"
              value={deviceId ?? undefined}
              onChange={(id: number) => setDeviceId(id)}
              options={devices.map((d) => ({ value: d.id, label: d.name || d.device_id }))}
            />
            <Button icon={<ReloadOutlined />} onClick={() => deviceId && loadOverview(deviceId)}>
              刷新
            </Button>
          </Space>
        }
      >
        <Paragraph type="secondary">
          设备用蓝牙识别已配对的手机：手机在附近时计入在场，人走开后自动结束。
          <Text strong>无需维持蓝牙连接</Text>——手机蓝牙开着即可，iPhone 蓝牙列表里显示「未连接」是正常状态。
          手机密钥只保存在设备本地，不会上传服务器。
        </Paragraph>
        <Row gutter={[16, 16]}>
          <Col xs={24} md={12}>
            <Card size="small" title="当前状态">
              <Space direction="vertical" size="small">
                <Space size="middle">
                  {statusTag}
                  {overview?.stats.today.reminders !== undefined && (
                    <Text type="secondary">今日久坐提醒 {overview.stats.today.reminders} 次</Text>
                  )}
                </Space>
                <Space size="large">
                  <Statistic title="今日在场" value={fmtDuration(overview?.stats.today.present_seconds ?? 0)} />
                  <Statistic title="今日离开" value={fmtDuration(overview?.stats.today.absent_seconds ?? 0)} />
                </Space>
                {state?.last_heartbeat_at && (
                  <Text type="secondary">最近心跳：{dayjs(state.last_heartbeat_at).format('HH:mm:ss')}</Text>
                )}
              </Space>
            </Card>
          </Col>
          <Col xs={24} md={12}>
            <Card size="small" title="手机配对">
              <Space direction="vertical" size="small" style={{ width: '100%' }}>
                <Space size="middle">
                  {!pairing?.enrolled && pairing?.clear_requested && <Tag color="orange">等待设备清除</Tag>}
                  {!pairing?.enrolled && !pairing?.clear_requested && (
                    pairing?.enroll_requested
                      ? <Tag color="processing">配对窗口进行中</Tag>
                      : <Tag>未配对</Tag>
                  )}
                  {pairing?.enrolled && <Tag color="green">已配对</Tag>}
                  {pairing?.enrolled && pairing.fingerprint && (
                    <Text type="secondary">指纹 {pairing.fingerprint}</Text>
                  )}
                  {pairing?.enrolled_at && (
                    <Text type="secondary">{dayjs(pairing.enrolled_at).format('YYYY-MM-DD HH:mm')} 配对</Text>
                  )}
                </Space>
                {pairing?.enroll_requested && (
                  <Alert
                    type="info"
                    showIcon
                    message={`配对窗口至 ${pairing.enroll_expires_at ? dayjs(pairing.enroll_expires_at).format('HH:mm:ss') : ''}`}
                    description="打开 iPhone「设置 → 蓝牙」，稍等片刻会出现 Dibao 设备，点击连接并确认配对。设备约 1 分钟内自动开窗，无需走到设备前操作。"
                  />
                )}
                <Space>
                  <Button
                    type="primary"
                    ghost={!pairing?.enroll_requested}
                    loading={startingEnroll}
                    onClick={startEnroll}
                  >
                    {pairing?.enrolled ? '重新配对手机' : '开始配对手机'}
                  </Button>
                  {pairing?.enrolled && (
                    <Popconfirm
                      title="清除手机配对？"
                      description="设备下次同步后会删除本地手机密钥，之后需要重新配对。"
                      onConfirm={async () => {
                        if (!deviceId) return;
                        try {
                          await api.clearPomodoroPairing(deviceId);
                          message.success('已请求清除配对，设备下次同步后生效');
                          await loadOverview(deviceId, true);
                        } catch (err) {
                          message.error(errorText(err, '清除配对失败'));
                        }
                      }}
                    >
                      <Button danger>清除配对</Button>
                    </Popconfirm>
                  )}
                </Space>
                <Text type="secondary" style={{ fontSize: 12 }}>
                  配对失败时（例如 iPhone 还留着旧记录），先在 iPhone 上忽略设备再来一次。
                </Text>
              </Space>
            </Card>
          </Col>
        </Row>
      </Card>

      <Card title="策略">
        <Form
          form={form}
          layout="vertical"
          onFinish={saveSettings}
          initialValues={{ enabled: true, sit_minutes: 45, away_timeout_seconds: 60, rssi_threshold: -85 }}
        >
          <Row gutter={16}>
            <Col xs={12} md={6}>
              <Form.Item name="enabled" label="启用久坐提醒" valuePropName="checked">
                <Switch />
              </Form.Item>
            </Col>
            <Col xs={12} md={9}>
              <Form.Item
                name="sit_minutes"
                label="久坐阈值（分钟）"
                rules={[{ required: true, message: '请输入久坐阈值' }]}
                extra="连续在场超过该时长时，设备屏幕会提示起身活动，人走开后自动恢复计时。"
              >
                <InputNumber min={5} max={180} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
          </Row>
          <Collapse
            ghost
            items={[{
              key: 'advanced',
              label: '高级设置',
              children: (
                <Row gutter={16}>
                  <Col xs={12} md={6}>
                    <Form.Item
                      name="away_timeout_seconds"
                      label="离场判定（秒）"
                      rules={[{ required: true }]}
                      extra="手机信号消失超过该时长才判定离开，防止锁屏时偶发漏检。"
                    >
                      <InputNumber min={10} max={600} style={{ width: '100%' }} />
                    </Form.Item>
                  </Col>
                  <Col xs={12} md={6}>
                    <Form.Item
                      name="rssi_threshold"
                      label="信号强度阈值（dBm）"
                      rules={[{ required: true }]}
                      extra="低于该强度的信号不算在场。数值越小越宽容。"
                    >
                      <InputNumber min={-100} max={-30} style={{ width: '100%' }} />
                    </Form.Item>
                  </Col>
                </Row>
              ),
            }]}
          />
          <Button type="primary" htmlType="submit" loading={saving}>
            保存策略
          </Button>
        </Form>
      </Card>

      <Card title="最近 7 天">
        <ResponsiveContainer width="100%" height={240}>
          <BarChart data={weekData}>
            <CartesianGrid strokeDasharray="3 3" />
            <XAxis dataKey="date" />
            <YAxis unit="分" />
            <Tooltip />
            <Legend />
            <Bar dataKey="在场" fill="#52c41a" />
            <Bar dataKey="离开" fill="#1677ff" />
          </BarChart>
        </ResponsiveContainer>
      </Card>
    </Space>
  );
}
