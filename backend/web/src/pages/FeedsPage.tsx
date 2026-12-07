import { useEffect, useState } from 'react';
import {
  App as AntApp, Alert, Button, Card, Drawer, Empty, Form, Input, List, Modal, Popconfirm, Space,
  Switch, Table, Tag, Tooltip, Typography, Upload,
} from 'antd';
import type { UploadProps } from 'antd';
import { DeleteOutlined, EditOutlined, EyeOutlined, PlusOutlined, ReloadOutlined, SearchOutlined, UploadOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { api, ApiError } from '../api';
import type { Feed, FeedItem, FeedPreview } from '../types';

const { Text } = Typography;

function fetchTag(feed: Feed) {
  if (!feed.enabled) return <Tag>已停用</Tag>;
  if (feed.fetch_state === 'failed') return <Tooltip title={feed.last_error}><Tag color="red">采集失败</Tag></Tooltip>;
  if (feed.fetch_state === 'waiting') return <Tag color="orange">等待代理</Tag>;
  return <Tag color="green">正常</Tag>;
}

export function FeedsPage() {
  const { message, modal } = AntApp.useApp();
  const [feeds, setFeeds] = useState<Feed[]>([]);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [addOpen, setAddOpen] = useState(false);
  const [preview, setPreview] = useState<FeedPreview | null>(null);
  const [previewLoading, setPreviewLoading] = useState(false);
  const [saving, setSaving] = useState(false);
  const [form] = Form.useForm<{ url: string; name?: string; enabled: boolean; interest_filter_enabled: boolean }>();
  const [editing, setEditing] = useState<Feed | null>(null);
  const [editSaving, setEditSaving] = useState(false);
  const [editForm] = Form.useForm<{ alias: string; enabled: boolean; interest_filter_enabled: boolean }>();

  const [itemsFeed, setItemsFeed] = useState<Feed | null>(null);
  const [items, setItems] = useState<FeedItem[]>([]);
  const [itemsLoading, setItemsLoading] = useState(false);
  const [itemsTotal, setItemsTotal] = useState(0);
  const [itemsOffset, setItemsOffset] = useState(0);
  const [itemQuery, setItemQuery] = useState('');
  const [hideFiltered, setHideFiltered] = useState(false);

  async function load() {
    setLoading(true);
    try {
      const data = await api.feeds();
      setFeeds(data.feeds);
      setError('');
    } catch (err) {
      setError(err instanceof Error ? err.message : '加载订阅失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => {
    void load();
  }, []);

  async function run(action: () => Promise<unknown>, success: string) {
    try {
      await action();
      message.success(success);
      await load();
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '操作失败');
    }
  }

  async function doPreview() {
    const url = form.getFieldValue('url')?.trim();
    if (!url) {
      message.warning('请先填写 RSS 地址');
      return;
    }
    setPreviewLoading(true);
    setPreview(null);
    try {
      setPreview(await api.previewFeed(url));
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '预览失败');
    } finally {
      setPreviewLoading(false);
    }
  }

  async function createFeed() {
    const values = await form.validateFields();
    setSaving(true);
    try {
      await api.createFeed({
        url: values.url.trim(),
        name: preview?.title || undefined,
        alias: values.name?.trim() || undefined,
        enabled: values.enabled,
        interest_filter_enabled: values.interest_filter_enabled,
      });
      message.success('订阅已添加');
      setAddOpen(false);
      setPreview(null);
      form.resetFields();
      await load();
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '添加失败');
    } finally {
      setSaving(false);
    }
  }

  function openEdit(feed: Feed) {
    setEditing(feed);
    editForm.setFieldsValue({
      alias: feed.alias,
      enabled: feed.enabled,
      interest_filter_enabled: feed.interest_filter_enabled,
    });
  }

  async function saveEdit() {
    if (!editing) return;
    const values = await editForm.validateFields();
    setEditSaving(true);
    try {
      await api.updateFeed(editing.id, {
        alias: values.alias.trim(),
        enabled: values.enabled,
        interest_filter_enabled: values.interest_filter_enabled,
      });
      message.success('订阅已更新');
      setEditing(null);
      await load();
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '保存失败');
    } finally {
      setEditSaving(false);
    }
  }

  async function openItems(feed: Feed, offset = 0, q = itemQuery, hide = hideFiltered) {
    setItemsFeed(feed);
    setItemsLoading(true);
    if (offset === 0) setItems([]);
    try {
      const data = await api.feedItems(feed.id, { offset, limit: 30, q, hideFiltered: hide });
      setItems(offset === 0 ? data.items : [...items, ...data.items]);
      setItemsTotal(data.total);
      setItemsOffset(offset);
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '加载条目失败');
    } finally {
      setItemsLoading(false);
    }
  }

  const uploadProps = (feed: Feed): UploadProps => ({
    accept: 'image/jpeg,image/png',
    showUploadList: false,
    beforeUpload: (file) => {
      api.uploadCover(feed.id, file as File)
        .then(() => { message.success('封面已更新'); void load(); })
        .catch((err) => message.error(err instanceof ApiError ? err.message : '上传失败'));
      return false;
    },
  });

  const columns = [
    {
      title: '订阅',
      dataIndex: 'name',
      render: (_: unknown, feed: Feed) => (
        <Space direction="vertical" size={0}>
          <Space size={6}>{fetchTag(feed)}<Text strong>{feed.name}</Text></Space>
          <Text type="secondary" style={{ fontSize: 12 }}>{feed.source_name !== feed.name ? feed.source_name : feed.url}</Text>
        </Space>
      ),
    },
    {
      title: '启用', dataIndex: 'enabled', width: 70,
      render: (enabled: boolean, feed: Feed) => (
        <Switch size="small" checked={enabled} onChange={(value) => void run(() => api.updateFeed(feed.id, { enabled: value }), value ? '已启用' : '已停用')} />
      ),
    },
    {
      title: '兴趣过滤', dataIndex: 'interest_filter_enabled', width: 90,
      render: (enabled: boolean, feed: Feed) => (
        <Switch size="small" checked={enabled} onChange={(value) => void run(() => api.updateFeed(feed.id, { interest_filter_enabled: value }), value ? '已开启兴趣过滤' : '已关闭兴趣过滤')} />
      ),
    },
    {
      title: '条目', dataIndex: 'item_count', width: 80,
      render: (count: number, feed: Feed) => <Text>{count}<Text type="secondary" style={{ fontSize: 12 }}> / 今日 {feed.today_count}</Text></Text>,
    },
    {
      title: '最近成功', dataIndex: 'last_success_at', width: 120, responsive: ['md' as const],
      render: (value: string | null) => value ? dayjs(value).format('MM-DD HH:mm') : <Text type="secondary">—</Text>,
    },
    {
      title: '操作', key: 'actions', width: 280,
      render: (_: unknown, feed: Feed) => (
        <Space size={4} wrap>
          <Button size="small" icon={<EditOutlined />} onClick={() => openEdit(feed)}>编辑</Button>
          <Button size="small" icon={<EyeOutlined />} onClick={() => void openItems(feed)}>条目</Button>
          <Button size="small" icon={<ReloadOutlined />} onClick={() => void run(() => api.refreshFeed(feed.id), '已安排刷新')}>刷新</Button>
          <Upload {...uploadProps(feed)}><Button size="small" icon={<UploadOutlined />}>封面</Button></Upload>
          <Popconfirm title="删除订阅？" description="源仍被其他用户订阅时会保留。" onConfirm={() => void run(() => api.deleteFeed(feed.id), '已删除')}>
            <Button size="small" danger icon={<DeleteOutlined />} />
          </Popconfirm>
        </Space>
      ),
    },
  ];

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      {error && <Alert type="error" showIcon message={error} closable onClose={() => setError('')} />}
      <Card
        title="我的订阅"
        extra={
          <Space>
            <Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>
            <Button type="primary" icon={<PlusOutlined />} onClick={() => { setAddOpen(true); form.setFieldsValue({ enabled: true, interest_filter_enabled: false }); }}>
              添加订阅
            </Button>
          </Space>
        }
      >
        <Table rowKey="id" size="small" loading={loading} dataSource={feeds} columns={columns} pagination={false} scroll={{ x: 900 }} />
      </Card>

      <Modal
        title="添加 RSS 订阅"
        open={addOpen}
        onCancel={() => { setAddOpen(false); setPreview(null); }}
        onOk={() => void createFeed()}
        okText={preview ? '添加订阅' : '直接添加'}
        confirmLoading={saving}
        width={680}
        destroyOnClose
      >
        <Form form={form} layout="vertical" initialValues={{ enabled: true, interest_filter_enabled: false }}>
          <Form.Item name="url" label="RSS 地址" rules={[{ required: true, message: '请输入 RSS 地址' }]}>
            <Input placeholder="https://example.com/feed.xml" onChange={() => setPreview(null)} />
          </Form.Item>
          <Space wrap>
            <Button icon={<SearchOutlined />} loading={previewLoading} onClick={() => void doPreview()}>预览并校验</Button>
          </Space>
          <Form.Item name="name" label="显示名称（可选）" extra="只影响你的订阅列表，不会修改共享源名称" style={{ marginTop: 16 }}>
            <Input placeholder="留空使用订阅源标题" maxLength={100} />
          </Form.Item>
          <Space size={24}>
            <Form.Item name="enabled" label="立即启用" valuePropName="checked"><Switch /></Form.Item>
            <Form.Item name="interest_filter_enabled" label="兴趣过滤" valuePropName="checked"><Switch /></Form.Item>
          </Space>
        </Form>
        {preview && (
          <Card size="small" title={preview.title || '预览'} extra={<Text type="secondary">{preview.item_count} 条</Text>} style={{ marginTop: 8 }}>
            {preview.description && <Text type="secondary">{preview.description}</Text>}
            <List
              size="small"
              dataSource={preview.items.slice(0, 6)}
              locale={{ emptyText: '没有解析到条目' }}
              renderItem={(item) => <List.Item><Text ellipsis>{item.title}</Text></List.Item>}
            />
          </Card>
        )}
      </Modal>

      <Modal
        title="编辑订阅"
        open={!!editing}
        onCancel={() => setEditing(null)}
        onOk={() => void saveEdit()}
        okText="保存"
        confirmLoading={editSaving}
        destroyOnClose
      >
        <Form form={editForm} layout="vertical">
          <Form.Item name="alias" label="显示名称" extra="留空时使用订阅源名称">
            <Input placeholder={editing?.source_name || '订阅源名称'} maxLength={100} />
          </Form.Item>
          <Space size={24}>
            <Form.Item name="enabled" label="启用" valuePropName="checked"><Switch /></Form.Item>
            <Form.Item name="interest_filter_enabled" label="兴趣过滤" valuePropName="checked"><Switch /></Form.Item>
          </Space>
        </Form>
      </Modal>

      <Drawer
        title={itemsFeed ? `${itemsFeed.name} · 条目` : '条目'}
        width={Math.min(720, window.innerWidth - 24)}
        open={!!itemsFeed}
        onClose={() => setItemsFeed(null)}
        extra={
          <Space>
            <Text type="secondary" style={{ fontSize: 12 }}>隐藏被过滤</Text>
            <Switch size="small" checked={hideFiltered} onChange={(value) => { setHideFiltered(value); if (itemsFeed) void openItems(itemsFeed, 0, itemQuery, value); }} />
          </Space>
        }
      >
        <Input.Search
          allowClear
          placeholder="搜索标题或译文"
          value={itemQuery}
          onChange={(e) => setItemQuery(e.target.value)}
          onSearch={(value) => { setItemQuery(value); if (itemsFeed) void openItems(itemsFeed, 0, value, hideFiltered); }}
          style={{ marginBottom: 12 }}
        />
        <List
          loading={itemsLoading && items.length === 0}
          dataSource={items}
          locale={{ emptyText: <Empty description="没有条目，等待采集或调整筛选" /> }}
          renderItem={(item) => (
            <List.Item>
              <List.Item.Meta
                title={
                  <Space size={6} wrap>
                    <a href={item.url} target="_blank" rel="noreferrer">{item.title}</a>
                    {item.interest_status === 'succeeded' && item.interest_score != null && (
                      <Tag color={item.interest_score >= 3 ? 'green' : 'default'}>{item.interest_score.toFixed(2)}</Tag>
                    )}
                    {item.interest_stale && <Tag color="orange">旧策略</Tag>}
                    {item.interest_status === 'failed' && <Tooltip title={item.interest_error}><Tag color="red">评分失败</Tag></Tooltip>}
                  </Space>
                }
                description={
                  <Space direction="vertical" size={2}>
                    {item.translated_title && item.original_title !== item.title && <Text type="secondary">{item.original_title}</Text>}
                    <Text type="secondary" style={{ fontSize: 12 }}>{dayjs(item.published_at || item.created_at).format('YYYY-MM-DD HH:mm')}</Text>
                  </Space>
                }
              />
            </List.Item>
          )}
        />
        {items.length < itemsTotal && (
          <Button block loading={itemsLoading} onClick={() => itemsFeed && void openItems(itemsFeed, itemsOffset + 30)} style={{ marginTop: 8 }}>
            加载更多（{items.length}/{itemsTotal}）
          </Button>
        )}
      </Drawer>
    </Space>
  );
}
