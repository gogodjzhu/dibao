import { useEffect, useState } from 'react';
import {
  App as AntApp,
  Alert,
  Button,
  Card,
  Empty,
  Input,
  Popconfirm,
  Select,
  Space,
  Table,
  Tag,
  Typography,
} from 'antd';
import { DeleteOutlined, PlusOutlined, ReloadOutlined } from '@ant-design/icons';
import { api, ApiError } from '../api';
import type { StockItem } from '../types';

const { Text } = Typography;

const MARKETS = [
  { value: 'sh', label: '沪市', placeholder: '600519 或 000001' },
  { value: 'sz', label: '深市', placeholder: '000001' },
  { value: 'bj', label: '北交所', placeholder: '830799' },
  { value: 'hk', label: '港股', placeholder: '00700' },
  { value: 'us', label: '美股', placeholder: 'AAPL' },
];

function changeColor(pct: number): string {
  if (pct > 0) return '#389e0d';
  if (pct < 0) return '#cf1322';
  return 'inherit';
}

export function StocksPage() {
  const { message } = AntApp.useApp();
  const [stocks, setStocks] = useState<StockItem[]>([]);
  const [refreshSeconds, setRefreshSeconds] = useState(0);
  const [market, setMarket] = useState('sh');
  const [code, setCode] = useState('');
  const [loading, setLoading] = useState(true);
  const [adding, setAdding] = useState(false);
  const [deleting, setDeleting] = useState<number | null>(null);

  async function load() {
    setLoading(true);
    try {
      const value = await api.stocks();
      setStocks(value.stocks);
      setRefreshSeconds(value.refresh_seconds);
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '加载关注列表失败');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => { void load(); }, []);

  async function add() {
    const value = code.trim();
    if (!value) {
      message.warning('请输入股票代码');
      return;
    }
    setAdding(true);
    try {
      await api.addStock(market, value);
      setCode('');
      await load();
      message.success('已添加关注');
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '添加失败');
    } finally {
      setAdding(false);
    }
  }

  async function updateAlias(id: number, alias: string) {
    try {
      await api.updateStockAlias(id, alias);
      await load();
      message.success('别名已保存');
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '保存别名失败');
    }
  }

  async function remove(id: number) {
    setDeleting(id);
    try {
      await api.deleteStock(id);
      await load();
      message.success('已取消关注');
    } catch (err) {
      message.error(err instanceof ApiError ? err.message : '删除失败');
    } finally {
      setDeleting(null);
    }
  }

  const placeholder = MARKETS.find((item) => item.value === market)?.placeholder;

  return (
    <Space direction="vertical" size={16} style={{ width: '100%', maxWidth: 900 }}>
      <Alert
        type="info"
        showIcon
        message="行情关注"
        description={
          refreshSeconds > 0
            ? `服务端每 ${refreshSeconds} 秒统一刷新一次所有用户关注的股票；设备按关注顺序轮播。`
            : '服务端会定时统一刷新所有用户关注的股票；设备按关注顺序轮播。'
        }
      />

      <Card title="添加股票">
        <Space.Compact style={{ width: '100%', maxWidth: 520 }}>
          <Select
            value={market}
            onChange={setMarket}
            options={MARKETS.map(({ value, label }) => ({ value, label }))}
            style={{ width: 110 }}
          />
          <Input
            value={code}
            placeholder={placeholder}
            onChange={(event) => setCode(event.target.value)}
            onPressEnter={() => void add()}
            allowClear
          />
          <Button type="primary" icon={<PlusOutlined />} loading={adding} onClick={() => void add()}>
            添加
          </Button>
        </Space.Compact>
        <Text type="secondary" style={{ display: 'block', marginTop: 8, fontSize: 12 }}>
          添加时会调用行情接口实时校验；沪市 000001 是上证指数，深市 000001 是平安银行，请先选对市场。
        </Text>
      </Card>

      <Card
        title="我的关注"
        extra={<Button icon={<ReloadOutlined />} loading={loading} onClick={() => void load()}>刷新</Button>}
      >
        <Table<StockItem>
          rowKey="id"
          size="middle"
          loading={loading}
          dataSource={stocks}
          pagination={{ pageSize: 20, showSizeChanger: false, hideOnSinglePage: true }}
          locale={{ emptyText: <Empty description="还没有关注的股票" /> }}
          columns={[
            { title: '名称', dataIndex: 'name', ellipsis: true },
            {
              title: '代码',
              dataIndex: 'code',
              width: 130,
              render: (value: string) => <Tag>{value}</Tag>,
            },
            {
              title: '别名',
              dataIndex: 'alias',
              width: 180,
              render: (_: unknown, row: StockItem) => (
                <Text
                  type={row.alias ? undefined : 'secondary'}
                  editable={{
                    onChange: (value) => {
                      const next = value.trim();
                      if (next !== row.alias) void updateAlias(row.id, next);
                    },
                    maxLength: 32,
                    tooltip: '设置别名，设备优先显示',
                  }}
                >
                  {row.alias || '点击设置'}
                </Text>
              ),
            },
            {
              title: '涨跌幅',
              dataIndex: 'change_pct',
              width: 120,
              render: (_: unknown, row: StockItem) => {
                if (!row.has_quote || row.change_pct === undefined) return <Text type="secondary">--</Text>;
                const pct = row.change_pct;
                return (
                  <Text strong style={{ color: changeColor(pct) }}>
                    {pct > 0 ? '+' : ''}{pct.toFixed(2)}%
                  </Text>
                );
              },
            },
            {
              title: '操作',
              width: 90,
              render: (_: unknown, row: StockItem) => (
                <Popconfirm
                  title="取消关注"
                  description={`确定不再关注 ${row.name}？`}
                  okText="删除"
                  cancelText="取消"
                  onConfirm={() => void remove(row.id)}
                >
                  <Button type="text" danger icon={<DeleteOutlined />} loading={deleting === row.id} />
                </Popconfirm>
              ),
            },
          ]}
        />
      </Card>
    </Space>
  );
}
