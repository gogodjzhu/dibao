import { useEffect, useState } from 'react';
import { App as AntApp, Alert, Button, Card, Empty, Form, Input, List, Modal, Popconfirm, Space, Tag, Typography } from 'antd';
import { CopyOutlined, LinkOutlined, ReloadOutlined, WifiOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { api, ApiError } from '../api';
import type { Device } from '../types';

const { Text, Paragraph } = Typography;

export function DevicesPage() {
  const { message } = AntApp.useApp();
  const [devices, setDevices] = useState<Device[]>([]);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [claiming, setClaiming] = useState(false);
  const [claimForm] = Form.useForm<{ code: string; name: string }>();
  const [renaming, setRenaming] = useState<Device | null>(null);
  const [renameForm] = Form.useForm<{ name: string }>();

  async function load() {
    setLoading(true);
    try {
      setDevices((await api.devices()).devices);
      setError('');
    } catch (err) {
      setError(err instanceof Error ? err.message : '加载设备失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(); }, []);

  async function claim(values: { code: string; name?: string }) {
    setClaiming(true);
    try {
      const device = await api.claimDevice(values.code.trim(), values.name?.trim() ?? '');
      message.success(`已绑定「${device.name || device.device_id}」`);
      claimForm.resetFields();
      await load();
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '绑定失败');
    } finally {
      setClaiming(false);
    }
  }

  async function rename() {
    if (!renaming) return;
    const values = await renameForm.validateFields();
    try {
      await api.updateDevice(renaming.id, values.name.trim());
      message.success('设备名称已更新');
      setRenaming(null);
      await load();
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '重命名失败');
    }
  }

  async function copy(value: string) {
    try {
      await navigator.clipboard.writeText(value);
      message.success('已复制');
    } catch {
      message.warning('复制失败，请手动选择文本');
    }
  }

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      {error && <Alert type="error" showIcon message={error} closable onClose={() => setError('')} />}
      <Card title="绑定新设备" extra={<WifiOutlined />}>
        <Paragraph type="secondary">
          设备首次配网后会显示 6 位配对码和二维码。把手机连回正常 WiFi，登录本页输入配对码即可完成绑定；设备会自动获取设备令牌并开始拉取内容。
        </Paragraph>
        <Form form={claimForm} layout="inline" onFinish={claim} style={{ rowGap: 12 }}>
          <Form.Item name="code" rules={[{ required: true, len: 6, message: '请输入 6 位配对码' }]}>
            <Input placeholder="6 位配对码" maxLength={6} size="large" style={{ width: 180, letterSpacing: 4 }} />
          </Form.Item>
          <Form.Item name="name">
            <Input placeholder="设备名称（可选）" maxLength={32} size="large" style={{ width: 200 }} />
          </Form.Item>
          <Form.Item>
            <Button type="primary" htmlType="submit" loading={claiming} size="large">绑定设备</Button>
          </Form.Item>
        </Form>
      </Card>

      <Card
        title="我的设备"
        extra={<Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>}
      >
        {devices.length === 0 ? <Empty description="还没有绑定设备" /> : (
          <List
            loading={loading}
            dataSource={devices}
            renderItem={(device) => (
              <List.Item
                actions={[
                  <Button key="rename" size="small" onClick={() => { setRenaming(device); renameForm.setFieldsValue({ name: device.name }); }}>重命名</Button>,
                  <Popconfirm
                    key="unbind"
                    title="解绑设备？"
                    description="设备会立即失去访问权限并回到配对状态。"
                    onConfirm={async () => {
                      try {
                        await api.unbindDevice(device.id);
                        message.success('设备已解绑');
                        await load();
                      } catch (err) {
                        message.error(err instanceof ApiError ? err.message : '解绑失败');
                      }
                    }}
                  >
                    <Button size="small" danger>解绑</Button>
                  </Popconfirm>,
                ]}
              >
                <List.Item.Meta
                  avatar={<WifiOutlined style={{ fontSize: 24, color: device.online ? '#52c41a' : '#999' }} />}
                  title={
                    <Space wrap>
                      <Text strong>{device.name || device.device_id}</Text>
                      {device.online ? <Tag color="green">在线</Tag> : <Tag>离线</Tag>}
                      {device.status !== 'active' && <Tag color="orange">{device.status}</Tag>}
                    </Space>
                  }
                  description={
                    <Space direction="vertical" size={2}>
                      <Text type="secondary">{device.device_id} · {device.model || 'ESP32-S3'} · 固件 {device.firmware_version || '—'}</Text>
                      <Text type="secondary">最近在线：{device.last_seen ? dayjs(device.last_seen).format('YYYY-MM-DD HH:mm:ss') : '从未'}</Text>
                      {device.current_title && <Text>当前内容：{device.current_title}</Text>}
                      <Space size={4}>
                        <LinkOutlined />
                        <Text copyable={{ text: device.nfc_url }} type="secondary" style={{ fontSize: 12 }}>{device.nfc_url}</Text>
                        <Button size="small" type="text" icon={<CopyOutlined />} onClick={() => void copy(device.nfc_url)}>复制 NFC 地址</Button>
                      </Space>
                    </Space>
                  }
                />
              </List.Item>
            )}
          />
        )}
      </Card>

      <Modal title="重命名设备" open={!!renaming} onCancel={() => setRenaming(null)} onOk={() => void rename()} okText="保存">
        <Form form={renameForm} layout="vertical">
          <Form.Item name="name" label="设备名称" rules={[{ required: true, message: '请输入名称' }]}>
            <Input maxLength={32} />
          </Form.Item>
        </Form>
      </Modal>
    </Space>
  );
}
