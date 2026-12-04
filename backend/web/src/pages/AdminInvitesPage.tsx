import { useEffect, useState } from 'react';
import { App as AntApp, Button, Card, Form, Input, InputNumber, Modal, Popconfirm, Space, Table, Tag, Typography } from 'antd';
import { CopyOutlined, PlusOutlined, ReloadOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { adminApi, AdminApiError } from '../admin-api';
import type { AdminInvite } from '../admin-api';

const { Text } = Typography;

export function AdminInvitesPage() {
  const { message } = AntApp.useApp();
  const [invites, setInvites] = useState<AdminInvite[]>([]);
  const [loading, setLoading] = useState(true);
  const [open, setOpen] = useState(false);
  const [saving, setSaving] = useState(false);
  const [form] = Form.useForm<{ note: string; max_uses: number; expires_days: number }>();

  async function load() {
    setLoading(true);
    try {
      setInvites((await adminApi.invites()).invites);
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '加载邀请码失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(); }, []);

  async function create() {
    const values = await form.validateFields();
    setSaving(true);
    try {
      const invite = await adminApi.createInvite(values);
      message.success(`邀请码 ${invite.code} 已创建`);
      setOpen(false);
      form.resetFields();
      await load();
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '创建失败');
    } finally {
      setSaving(false);
    }
  }

  async function copy(code: string) {
    try {
      await navigator.clipboard.writeText(code);
      message.success('邀请码已复制');
    } catch {
      message.warning('复制失败，请手动选择');
    }
  }

  async function revoke(invite: AdminInvite) {
    try {
      await adminApi.revokeInvite(invite.id);
      message.success('已作废');
      await load();
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '操作失败');
    }
  }

  const columns = [
    {
      title: '邀请码', dataIndex: 'code', width: 140,
      render: (code: string) => <Space><Text code strong>{code}</Text><Button size="small" type="text" icon={<CopyOutlined />} onClick={() => void copy(code)} /></Space>,
    },
    { title: '备注', dataIndex: 'note', ellipsis: true },
    { title: '使用', width: 90, render: (_: unknown, invite: AdminInvite) => `${invite.used_count} / ${invite.max_uses}` },
    { title: '过期', dataIndex: 'expires_at', width: 130, render: (v: string | null) => v ? dayjs(v).format('YYYY-MM-DD') : '永不过期' },
    {
      title: '状态', width: 100,
      render: (_: unknown, invite: AdminInvite) => {
        if (invite.revoked_at) return <Tag>已作废</Tag>;
        if (invite.expired) return <Tag color="orange">已过期</Tag>;
        if (invite.full) return <Tag color="blue">已用尽</Tag>;
        return <Tag color="green">可用</Tag>;
      },
    },
    { title: '创建者', dataIndex: 'created_by', width: 100 },
    {
      title: '操作', width: 90,
      render: (_: unknown, invite: AdminInvite) => !invite.revoked_at && (
        <Popconfirm title="作废该邀请码？" onConfirm={() => void revoke(invite)}>
          <Button size="small" danger>作废</Button>
        </Popconfirm>
      ),
    },
  ];

  return (
    <Card
      title="邀请码"
      extra={
        <Space>
          <Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>
          <Button type="primary" icon={<PlusOutlined />} onClick={() => { setOpen(true); form.setFieldsValue({ note: '', max_uses: 1, expires_days: 30 }); }}>创建邀请码</Button>
        </Space>
      }
    >
      <Table rowKey="id" size="small" loading={loading} dataSource={invites} columns={columns} scroll={{ x: 720 }} pagination={{ pageSize: 20 }} />
      <Modal title="创建邀请码" open={open} onCancel={() => setOpen(false)} onOk={() => void create()} confirmLoading={saving} okText="创建">
        <Form form={form} layout="vertical">
          <Form.Item name="note" label="备注">
            <Input placeholder="例如：朋友 A / 内测用户" maxLength={255} />
          </Form.Item>
          <Form.Item name="max_uses" label="最大使用次数" rules={[{ required: true }]}>
            <InputNumber min={1} max={1000} style={{ width: '100%' }} />
          </Form.Item>
          <Form.Item name="expires_days" label="有效天数" rules={[{ required: true }]} extra="0 表示永不过期">
            <InputNumber min={0} max={3650} style={{ width: '100%' }} />
          </Form.Item>
        </Form>
      </Modal>
    </Card>
  );
}
