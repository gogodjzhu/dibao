import { useEffect, useState } from 'react';
import { App as AntApp, Button, Card, Drawer, Input, List, Popconfirm, Space, Table, Tag, Tooltip, Typography } from 'antd';
import { DeleteOutlined, EditOutlined, EyeOutlined, ReloadOutlined, SearchOutlined } from '@ant-design/icons';
import dayjs from 'dayjs';
import { adminApi, AdminApiError } from '../admin-api';
import type { AdminSource } from '../admin-api';

const { Text } = Typography;

export function AdminSourcesPage() {
  const { message, modal } = AntApp.useApp();
  const [sources, setSources] = useState<AdminSource[]>([]);
  const [loading, setLoading] = useState(true);
  const [query, setQuery] = useState('');
  const [itemsSource, setItemsSource] = useState<AdminSource | null>(null);
  const [items, setItems] = useState<{ id: number; title: string; translated_title: string; url: string; published_at?: string | null; created_at: string; translation_status: string }[]>([]);
  const [itemsLoading, setItemsLoading] = useState(false);
  const [itemsTotal, setItemsTotal] = useState(0);
  const [itemsOffset, setItemsOffset] = useState(0);
  const [itemsQuery, setItemsQuery] = useState('');

  async function load(q = query) {
    setLoading(true);
    try {
      setSources((await adminApi.sources(q)).sources);
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '加载源失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(''); }, []);

  async function refresh(source: AdminSource) {
    try {
      await adminApi.refreshSource(source.id);
      message.success('已安排刷新');
      await load();
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '刷新失败');
    }
  }

  function remove(source: AdminSource) {
    modal.confirm({
      title: `删除源「${source.name}」？`,
      content: `该源有 ${source.subscribers} 个订阅、${source.items} 条条目，删除会同时移除订阅关系与条目数据。此操作不可恢复。`,
      okText: '强制删除',
      okButtonProps: { danger: true },
      onOk: async () => {
        try {
          await adminApi.deleteSource(source.id, true);
          message.success('源已删除');
          await load();
        } catch (err) {
          message.error(err instanceof AdminApiError ? err.message : '删除失败');
        }
      },
    });
  }

  function rename(source: AdminSource) {
    let value = source.name;
    modal.confirm({
      title: '重命名共享源',
      content: <Input defaultValue={source.name} onChange={(e) => { value = e.target.value; }} maxLength={100} />,
      onOk: async () => {
        try {
          await adminApi.updateSource(source.id, value.trim());
          message.success('名称已更新');
          await load();
        } catch (err) {
          message.error(err instanceof AdminApiError ? err.message : '重命名失败');
        }
      },
    });
  }

  async function openItems(source: AdminSource, offset = 0, q = itemsQuery) {
    setItemsSource(source);
    setItemsLoading(true);
    if (offset === 0) setItems([]);
    try {
      const data = await adminApi.sourceItems(source.id, offset, 30, q);
      setItems(offset === 0 ? data.items : [...items, ...data.items]);
      setItemsTotal(data.total);
      setItemsOffset(offset);
    } catch (err) {
      message.error(err instanceof AdminApiError ? err.message : '加载条目失败');
    } finally {
      setItemsLoading(false);
    }
  }

  const columns = [
    {
      title: '源', dataIndex: 'name',
      render: (_: unknown, source: AdminSource) => (
        <Space direction="vertical" size={0}>
          <Space><Text strong>{source.name}</Text>{stateTag(source)}</Space>
          <Text type="secondary" style={{ fontSize: 12 }}>{source.url}</Text>
        </Space>
      ),
    },
    { title: '订阅', dataIndex: 'subscribers', width: 70 },
    { title: '条目', width: 100, render: (_: unknown, source: AdminSource) => `${source.items} / 今日 ${source.items_today}` },
    { title: '最近成功', dataIndex: 'last_success_at', width: 130, render: (v: string | null) => v ? dayjs(v).format('MM-DD HH:mm') : '—' },
    { title: '代理', dataIndex: 'last_proxy_id', width: 100, render: (v: string) => v || '—' },
    {
      title: '操作', width: 250,
      render: (_: unknown, source: AdminSource) => (
        <Space>
          <Button size="small" icon={<EyeOutlined />} onClick={() => void openItems(source)}>条目</Button>
          <Button size="small" icon={<ReloadOutlined />} onClick={() => void refresh(source)}>刷新</Button>
          <Button size="small" icon={<EditOutlined />} onClick={() => rename(source)} />
          <Popconfirm title="删除该源？" onConfirm={() => remove(source)}>
            <Button size="small" danger icon={<DeleteOutlined />} />
          </Popconfirm>
        </Space>
      ),
    },
  ];

  return (
    <Card
      title="共享源"
      extra={
        <Space>
          <Input.Search allowClear prefix={<SearchOutlined />} placeholder="搜索名称或 URL" onSearch={(v) => { setQuery(v); void load(v); }} style={{ width: 260 }} />
          <Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>
        </Space>
      }
    >
      <Table rowKey="id" size="small" loading={loading} dataSource={sources} columns={columns} scroll={{ x: 900 }} pagination={{ pageSize: 20 }} />
      <Drawer
        title={itemsSource ? `${itemsSource.name} · 条目` : '条目'}
        width={Math.min(680, window.innerWidth - 24)}
        open={!!itemsSource}
        onClose={() => setItemsSource(null)}
      >
        <Input.Search
          allowClear
          placeholder="搜索标题或译文"
          value={itemsQuery}
          onChange={(e) => setItemsQuery(e.target.value)}
          onSearch={(v) => { setItemsQuery(v); if (itemsSource) void openItems(itemsSource, 0, v); }}
          style={{ marginBottom: 12 }}
        />
        <List
          loading={itemsLoading && items.length === 0}
          dataSource={items}
          renderItem={(item) => (
            <List.Item>
              <List.Item.Meta
                title={<a href={item.url} target="_blank" rel="noreferrer">{item.title}</a>}
                description={<Space direction="vertical" size={2}>
                  {item.translated_title && <Text type="secondary">{item.translated_title}</Text>}
                  <Text type="secondary" style={{ fontSize: 12 }}>{dayjs(item.published_at || item.created_at).format('YYYY-MM-DD HH:mm')} · 翻译 {item.translation_status || '—'}</Text>
                </Space>}
              />
            </List.Item>
          )}
        />
        {items.length < itemsTotal && (
          <Button block loading={itemsLoading} onClick={() => itemsSource && void openItems(itemsSource, itemsOffset + 30)} style={{ marginTop: 8 }}>
            加载更多（{items.length}/{itemsTotal}）
          </Button>
        )}
      </Drawer>
    </Card>
  );
}

function stateTag(source: AdminSource) {
  if (!source.enabled) return <Tag>停用</Tag>;
  if (source.fetch_state === 'failed') return <Tooltip title={source.last_error}><Tag color="red">失败</Tag></Tooltip>;
  if (source.fetch_state === 'waiting') return <Tag color="orange">等待代理</Tag>;
  return <Tag color="green">正常</Tag>;
}
