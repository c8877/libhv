<template>
  <div class="sec">
    <div class="panel">
      <div class="panel-head">
        <h2>管理台 HTTPS</h2>
        <span class="muted">relay 管理面监听与证书状态</span>
        <span class="spacer" />
        <el-button :loading="loading" @click="load">刷新</el-button>
      </div>

      <el-alert v-if="!loading && tls && !tls.tls_enabled" type="warning" :closable="false" show-icon
                title="管理台当前为明文 HTTP"
                description="建议使用 --admin-tls-selfsigned 或 --admin-tls-cert/--admin-tls-key 启用 TLS；非回环明文监听默认已被拒绝。" />

      <el-descriptions :column="isPhone ? 1 : 2" size="small" border class="sec-kv">
        <el-descriptions-item label="监听地址">
          <code class="mono">{{ tls.addr || '—' }}</code>
        </el-descriptions-item>
        <el-descriptions-item label="协议">
          <el-tag :type="tls.tls_enabled ? 'success' : 'warning'" size="small" effect="plain">
            {{ tls.tls_enabled ? 'HTTPS（TLS）' : '明文 HTTP' }}
          </el-tag>
          <el-tag v-if="tls.allow_plaintext" type="danger" size="small" effect="plain" class="sec-tag">
            已显式允许明文
          </el-tag>
        </el-descriptions-item>
        <el-descriptions-item label="证书类型">
          {{ !tls.tls_enabled ? '未启用' : (tls.self_signed ? '自签证书' : '外部证书') }}
        </el-descriptions-item>
        <el-descriptions-item label="证书路径">
          <code class="mono">{{ tls.cert_path || '—' }}</code>
        </el-descriptions-item>
        <template v-if="tls.tls_enabled">
          <el-descriptions-item label="主体（Subject）">
            <span class="mono sec-break">{{ tls.subject || '—' }}</span>
          </el-descriptions-item>
          <el-descriptions-item label="签发者（Issuer）">
            <span class="mono sec-break">{{ tls.issuer || '—' }}</span>
          </el-descriptions-item>
          <el-descriptions-item label="序列号">
            <code class="mono sec-break">{{ tls.serial || '—' }}</code>
          </el-descriptions-item>
          <el-descriptions-item label="到期时间">
            {{ tls.not_after_ms ? fmtTime(tls.not_after_ms) : '—' }}
            <el-tag v-if="tls.days_left !== undefined" size="small" :type="daysType(tls.days_left)"
                    effect="plain" class="sec-tag">剩余 {{ tls.days_left }} 天</el-tag>
          </el-descriptions-item>
          <el-descriptions-item label="公钥固定（SPKI pin）" :span="isPhone ? 1 : 2">
            <div class="sec-pin">
              <code class="mono sec-break">{{ tls.pin || '—' }}</code>
              <el-button v-if="tls.pin" link type="primary" size="small"
                         @click="copyText(tls.pin, '已复制证书公钥固定串')">复制</el-button>
            </div>
            <div class="muted">一键安装命令用它通过 `curl --pinnedpubkey` 固定证书，无需关闭 TLS 校验。</div>
          </el-descriptions-item>
          <el-descriptions-item label="证书文件" :span="isPhone ? 1 : 2">
            <el-button v-if="tls.cert_pem" size="small" @click="downloadTlsCert">下载证书 PEM</el-button>
            <span v-if="tls.error" class="muted">读取失败：{{ tls.error }}</span>
          </el-descriptions-item>
        </template>
      </el-descriptions>

      <div class="hint muted">
        证书在当前监听端口配置了命令参数时生效；自签证书到期前 30 天自动重签，外部证书需自行到期前更换并重启 relay。
      </div>
    </div>

    <div class="panel">
      <div class="panel-head">
        <h2>插件包签名</h2>
        <span class="muted">Ed25519 签名链与设备信任公钥</span>
      </div>

      <el-alert v-if="ps && ps.ready === false" type="error" :closable="false" show-icon
                :title="'读取插件签名公钥失败：' + (ps.error || '未知错误')" />

      <el-descriptions :column="isPhone ? 1 : 2" size="small" border class="sec-kv">
        <el-descriptions-item label="签名算法">Ed25519</el-descriptions-item>
        <el-descriptions-item label="公钥指纹（SHA-256）">
          <div class="sec-pin">
            <code class="mono sec-break">{{ ps.fingerprint || '—' }}</code>
            <el-button v-if="ps.fingerprint" link type="primary" size="small"
                       @click="copyText(ps.fingerprint, '已复制公钥指纹')">复制</el-button>
          </div>
        </el-descriptions-item>
        <el-descriptions-item label="relay 公钥文件">
          <code class="mono sec-break">{{ ps.pub_path || '—' }}</code>
        </el-descriptions-item>
        <el-descriptions-item label="设备信任锚">
          <code class="mono sec-break">{{ ps.device_path || '—' }}</code>
          <div class="muted">一键安装脚本会把公钥写入设备该文件；设备上也支持配置 `plugin_pubkey_file`。</div>
        </el-descriptions-item>
      </el-descriptions>

      <div v-if="ps && ps.public_key" class="sec-pem">
        <div class="sec-pem-head">
          <span class="muted">公钥 PEM</span>
          <span class="spacer" />
          <el-button size="small" @click="copyText(ps.public_key, '已复制插件签名公钥')">复制</el-button>
          <el-button size="small" @click="downloadPubkey">下载公钥</el-button>
        </div>
        <pre class="sec-pre">{{ ps.public_key }}</pre>
      </div>
      <div class="hint muted">
        部署插件时 relay 用本机私钥对包原始字节签名，设备在存在信任公钥时强制验签，缺签名或验签失败会直接拒绝安装。
        更换密钥会改变公钥指纹，需要同步更新所有设备的信任锚。
      </div>
    </div>

    <div class="panel">
      <div class="panel-head">
        <h2>接入安全等级</h2>
        <span class="spacer" />
        <el-button size="small" @click="$router.push('/settings')">去设置修改</el-button>
      </div>
      <el-descriptions :column="1" size="small" border class="sec-kv">
        <el-descriptions-item label="当前等级">
          <el-tag size="small" type="primary" effect="plain">{{ profileName }}</el-tag>
        </el-descriptions-item>
        <el-descriptions-item label="说明">
          {{ profileDesc }}
        </el-descriptions-item>
      </el-descriptions>
    </div>
  </div>
</template>

<script setup>
import { computed, onMounted, ref } from 'vue'
import { Api } from '@/shared/api.js'
import { copyText, downloadBlob, time } from '@/shared/utils.js'
import { useBreakpoint } from '@/shared/useBreakpoint.js'

const { isPhone } = useBreakpoint()
const loading = ref(false)
const st = ref({})
const tls = computed(() => st.value.admin_tls || {})
const ps = computed(() => st.value.plugin_sign || {})

const PROFILE_NAMES = {
  0: '0 · 不认证直连',
  1: '1 · dtk 认证',
  2: '2 · TLS + dtk',
  3: '3 · 双向证书（mTLS）',
}
const PROFILE_DESCS = {
  0: '设备直连，不校验 dtk，适合完全可信的内网。',
  1: '设备持 dtk 令牌认证，链路不加密。',
  2: 'relay 与设备之间使用 TLS，并校验 dtk 令牌。',
  3: '双向证书 + dtk，证书主体必须与设备身份一致，适合高安全场景。',
}
const profileVal = computed(() => Number(st.value.security_profile) || 0)
const profileName = computed(() => PROFILE_NAMES[profileVal.value] || String(profileVal.value))
const profileDesc = computed(() => PROFILE_DESCS[profileVal.value] || '')

function fmtTime(ms) {
  if (!ms) return '—'
  return time(ms)
}
function daysType(days) {
  const warn = Number(st.value.cert_warn_days) || 30
  const crit = Number(st.value.cert_crit_days) || 7
  if (days <= crit) return 'danger'
  if (days <= warn) return 'warning'
  return 'success'
}
function downloadTlsCert() {
  const pem = tls.value.cert_pem || ''
  if (!pem) return
  downloadBlob(new Blob([pem], { type: 'application/x-pem-file' }), 'admin.crt')
}
function downloadPubkey() {
  const pem = ps.value.public_key || ''
  if (!pem) return
  downloadBlob(new Blob([pem], { type: 'application/x-pem-file' }), 'rtunnel-plugin-signing.pub.pem')
}

async function load() {
  loading.value = true
  try {
    st.value = await Api.get('/api/v1/security/overview')
  } catch (e) {
    ElMessage.error('读取安全信息失败：' + (e && e.message ? e.message : e))
  } finally {
    loading.value = false
  }
}

onMounted(load)
</script>

<style scoped>
.sec { display: flex; flex-direction: column; gap: 14px; }
.sec-kv :deep(.el-descriptions__label) { width: 150px; color: var(--el-text-color-secondary); font-weight: 400; }
.sec-kv :deep(.el-descriptions__content) { font-size: 13px; }
.sec-break { word-break: break-all; white-space: pre-wrap; }
.sec-tag { margin-left: 6px; }
.sec-pin { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
.sec-pem { margin-top: 12px; border: 1px solid var(--el-border-color-lighter); border-radius: 8px; overflow: hidden; }
.sec-pem-head { display: flex; align-items: center; gap: 8px; padding: 8px 10px; background: var(--el-fill-color-lighter); }
.sec-pre { margin: 0; padding: 10px; font-size: 12px; line-height: 1.5; white-space: pre-wrap; word-break: break-all;
  font-family: ui-monospace, SFMono-Regular, Menlo, monospace; background: var(--el-fill-color-light); }
.hint { margin-top: 10px; font-size: 12px; line-height: 1.6; }
</style>
