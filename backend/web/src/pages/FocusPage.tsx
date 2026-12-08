import { useEffect, useMemo, useState } from 'react';
import {
  App as AntApp,
  Alert,
  Button,
  Card,
  Col,
  Empty,
  Form,
  InputNumber,
  Popconfirm,
  Row,
  Select,
  Space,
  Statistic,
  Switch,
  Table,
  Tag,
  Typography,
} from 'antd';
import { ClockCircleOutlined, ReloadOutlined } from '@ant-design/icons';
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
import type { Device, PomodoroOverview, PomodoroSession, PomodoroSettings } from '../types';

const { Text, Paragraph } = Typography;

function errorText(err: unknown, fallback: string) {
  return err instanceof ApiError ? err.message : fallback;
}

function stateLabel(state: string) {
  if (state === 'work') return '专注中';
  if (state === 'rest') return '休息中';
  return '未检测到手机';
}

export function FocusPage() {
  const { message } = AntApp.useApp();
  const [devices, setDevices] = useState<Device[]>([]);
  const [deviceId, setDeviceId] = useState<number | null>(null);
  const [overview, setOverview] = useState<PomodoroOverview | null>(null);
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);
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
    work: Math.round(day.work_seconds / 60),
    rest: Math.round(day.rest_seconds / 60),
    pomodoros: day.pomodoros,
  })), [overview]);

  const sessionsColumns = [
    {
      title: '开始',
      dataIndex: 'started_at',
      render: (value: string) => dayjs(value).format('MM-DD HH:mm'),
    },
    {
      title: '类型',
      dataIndex: 'kind',
      render: (value: string) => value === 'work'
        ? <Tag color="green">工作</Tag>
        : <Tag color="blue">休息</Tag>,
    },
    {
      title: '时长',
      dataIndex: 'duration_seconds',
      render: (value: number) => `${Math.round(value / 60)} 分钟`,
    },
    {
      title: '番茄',
      dataIndex: 'pomodoros',
      render: (value: number) => value || '—',
    },
    {
      title: '完成',
      dataIndex: 'completed',
      render: (value: boolean) => value ? <Tag color="success">已达标</Tag> : <Tag>未达标</Tag>,
    },
  ];

  async function save(values: PomodoroSettings) {
    if (!deviceId) return;
    setSaving(true);
    try {
      const data = await api.updateDevicePomodoro(deviceId, values);
      setOverview(data);
      form.setFieldsValue(data.settings);
      message.success('专注配置已保存');
    } catch (err) {
      message.error(errorText(err, '保存失败'));
    } finally {
      setSaving(false);
    }
  }

  async function clearPairing() {
    if (!deviceId) return;
    try {
      await api.clearPomodoroPairing(deviceId);
      message.success('已请求清除配对，设备下次同步后生效');
      await loadOverview(deviceId, true);
    } catch (err) {
      message.error(errorText(err, '清除配对失败'));
    }
  }

  if (!devices.length) {
    return (
      <Card title="专注" extra={<ClockCircleOutlined />}>
        {error && <Alert type="error" showIcon message={error} style={{ marginBottom: 12 }} />}
        <Empty description="还没有绑定设备" />
      </Card>
    );
  }

  const pairing = overview?.pairing;
  const state = overview?.state;
  const today = overview?.stats.today;

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      {error && <Alert type="error" showIcon message={error} closable onClose={() => setError('')} />}

      <Card
        title="专注"
        extra={(
          <Space>
            <Select
              value={deviceId ?? undefined}
              style={{ minWidth: 180 }}
              options={devices.map((device) => ({
                value: device.id,
                label: device.name || device.device_id,
              }))}
              onChange={(value) => setDeviceId(value)}
            />
            <Button icon={<ReloadOutlined />} loading={loading} onClick={() => deviceId && void loadOverview(deviceId)}>
              刷新
            </Button>
          </Space>
        )}
      >
        <Paragraph type="secondary">
          设备通过 BLE 识别已配对的 iPhone：手机在附近时计为工作，离开超时后计为休息。
          手机密钥只保存在设备本地，不会上传服务器。
        </Paragraph>
        <Row gutter={[16, 16]}>
          <Col xs={24} md={12}>
            <Card size="small" title="当前状态">
              <Space direction="vertical" size={6}>
                <Space>
                  <Tag color={state?.state === 'work' ? 'green' : state?.state === 'rest' ? 'blue' : 'default'}>
                    {stateLabel(state?.state ?? '')}
                  </Tag>
                  {state?.present ? <Tag color="processing">信号在场</Tag> : <Tag>无信号</Tag>}
                  {state?.rssi ? <Text type="secondary">RSSI {state.rssi} dBm</Text> : null}
                </Space>
                <Text type="secondary">
                  最近信号：{state?.last_seen_at ? dayjs(state.last_seen_at).format('YYYY-MM-DD HH:mm:ss') : '—'}
                </Text>
                <Text type="secondary">
                  状态更新：{state?.updated_at ? dayjs(state.updated_at).format('YYYY-MM-DD HH:mm:ss') : '设备尚未上报'}
                </Text>
              </Space>
            </Card>
          </Col>
          <Col xs={24} md={12}>
            <Card size="small" title="手机配对">
              <Space direction="vertical" size={6}>
                <Space>
                  {pairing?.enrolled
                    ? <Tag color="green">已配对</Tag>
                    : pairing?.enroll_requested
                      ? <Tag color="orange">等待手机配对</Tag>
                      : <Tag>未配对</Tag>}
                  {pairing?.clear_requested && <Tag color="orange">等待设备清除</Tag>}
                  {pairing?.fingerprint && <Text type="secondary">指纹 {pairing.fingerprint}</Text>}
                </Space>
                <Text type="secondary">
                  配对时间：{pairing?.enrolled_at ? dayjs(pairing.enrolled_at).format('YYYY-MM-DD HH:mm:ss') : '—'}
                </Text>
                <Text type="secondary" style={{ fontSize: 12 }}>
                  在设备本机页面「绑定 → 开始配对手机」触发配对，然后在 iPhone「设置 → 蓝牙」中选择设备。
                  如果 iPhone 仍保留旧配对记录，请先忽略设备再重试。
                </Text>
                <Space>
                  <Popconfirm
                    title="清除手机配对？"
                    description="设备下次同步后会删除本地 IRK，需要重新配对才能继续探测。"
                    onConfirm={() => void clearPairing()}
                    disabled={!pairing?.enrolled && !pairing?.clear_requested}
                  >
                    <Button danger size="small" disabled={!pairing?.enrolled && !pairing?.clear_requested}>
                      清除配对
                    </Button>
                  </Popconfirm>
                  {pairing?.enroll_requested && pairing.enroll_expires_at && (
                    <Text type="secondary" style={{ fontSize: 12 }}>
                      配对窗口至 {dayjs(pairing.enroll_expires_at).format('HH:mm:ss')}
                    </Text>
                  )}
                </Space>
              </Space>
            </Card>
          </Col>
        </Row>
      </Card>

      <Card title="策略" extra={<Text type="secondary">按设备保存</Text>}>
        <Form form={form} layout="vertical" onFinish={save}>
          <Row gutter={16}>
            <Col xs={24} md={6}>
              <Form.Item name="enabled" label="启用专注探测" valuePropName="checked">
                <Switch />
              </Form.Item>
            </Col>
            <Col xs={12} md={6}>
              <Form.Item name="focus_minutes" label="专注时长（分钟）" rules={[{ required: true, type: 'number', min: 5, max: 180 }]}>
                <InputNumber min={5} max={180} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
            <Col xs={12} md={6}>
              <Form.Item name="break_minutes" label="休息时长（分钟）" rules={[{ required: true, type: 'number', min: 1, max: 60 }]}>
                <InputNumber min={1} max={60} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
            <Col xs={12} md={6}>
              <Form.Item name="min_focus_minutes" label="最短计入（分钟）" rules={[{ required: true, type: 'number', min: 1, max: 180 }]}>
                <InputNumber min={1} max={180} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
            <Col xs={12} md={6}>
              <Form.Item name="away_timeout_seconds" label="离场判定（秒）" rules={[{ required: true, type: 'number', min: 10, max: 600 }]}>
                <InputNumber min={10} max={600} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
            <Col xs={12} md={6}>
              <Form.Item name="rssi_threshold" label="RSSI 阈值（dBm）" rules={[{ required: true, type: 'number', min: -100, max: -30 }]}>
                <InputNumber min={-100} max={-30} style={{ width: '100%' }} />
              </Form.Item>
            </Col>
            <Col xs={24} md={6}>
              <Form.Item name="report_sessions" label="上报会话统计" valuePropName="checked">
                <Switch />
              </Form.Item>
            </Col>
          </Row>
          <Button type="primary" htmlType="submit" loading={saving}>保存策略</Button>
        </Form>
      </Card>

      <Card title="今日">
        <Row gutter={[16, 16]}>
          <Col xs={12} md={6}><Statistic title="工作时长" value={Math.round((today?.work_seconds ?? 0) / 60)} suffix="分钟" /></Col>
          <Col xs={12} md={6}><Statistic title="休息时长" value={Math.round((today?.rest_seconds ?? 0) / 60)} suffix="分钟" /></Col>
          <Col xs={12} md={6}><Statistic title="完成番茄" value={today?.pomodoros ?? 0} suffix="个" /></Col>
          <Col xs={12} md={6}><Statistic title="达标休息" value={today?.breaks ?? 0} suffix="次" /></Col>
        </Row>
      </Card>

      <Card title="最近 7 天">
        <div style={{ width: '100%', height: 260 }}>
          <ResponsiveContainer>
            <BarChart data={weekData} margin={{ top: 8, right: 12, left: 0, bottom: 0 }}>
              <CartesianGrid strokeDasharray="3 3" vertical={false} />
              <XAxis dataKey="date" />
              <YAxis allowDecimals={false} unit=" 分" />
              <Tooltip />
              <Legend />
              <Bar dataKey="work" name="工作" fill="#52c41a" radius={[4, 4, 0, 0]} />
              <Bar dataKey="rest" name="休息" fill="#1677ff" radius={[4, 4, 0, 0]} />
            </BarChart>
          </ResponsiveContainer>
        </div>
      </Card>

      <Card title="最近会话">
        <Table<PomodoroSession>
          size="small"
          rowKey="session_id"
          dataSource={overview?.stats.recent ?? []}
          columns={sessionsColumns}
          pagination={false}
          locale={{ emptyText: '还没有会话记录' }}
        />
      </Card>
    </Space>
  );
}
