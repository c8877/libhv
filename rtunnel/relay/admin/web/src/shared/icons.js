import {
  ArrowDown, Avatar, Bell, Collection, Connection, Document, Fold, FolderOpened, Key, List, Loading, Lock,
  Memo, Share, UploadFilled, WarningFilled,
  ChatDotRound, MagicStick, Monitor, Moon, MoreFilled, Odometer, OfficeBuilding, Postcard, Refresh, Search, Setting, Sort,
  Reading, Sunny, Tickets, TrendCharts, Upload, User, UserFilled, Wallet,
  Aim, Box, Coin, Cpu, InfoFilled, Link, Promotion, SetUp, Tools, TopRight,
} from '@element-plus/icons-vue'

// 全局注册的图标；新增菜单图标时在这里补一项（nav.js 只写名字）
export const ICONS = {
  ArrowDown, Avatar, Bell, Collection, Connection, Document, Fold, FolderOpened, Key, List, Loading, Lock,
  Memo, Share, UploadFilled, WarningFilled,
  ChatDotRound, MagicStick, Monitor, Moon, MoreFilled, Odometer, OfficeBuilding, Postcard, Refresh, Search, Setting, Sort,
  Reading, Sunny, Tickets, TrendCharts, Upload, User, UserFilled, Wallet,
  Aim, Box, Coin, Cpu, Link, Promotion, SetUp, Tools, TopRight,
}

const warned = new Set()

// 未注册的图标名退回 Document，并在开发环境提示一次，避免文字顶到侧栏最左
export function iconOf(name) {
  if (ICONS[name]) return name
  if (import.meta.env.DEV && name && !warned.has(name)) {
    warned.add(name)
    console.warn('[icon] not registered: ' + name + '，已退回 Document')
  }
  return 'Document'
}
