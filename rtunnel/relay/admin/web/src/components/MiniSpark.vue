<template>
  <svg class="mini-spark" viewBox="0 0 600 120" preserveAspectRatio="none" role="img" :aria-label="label">
    <line x1="0" y1="10" x2="600" y2="10" class="grid-line" />
    <line x1="0" y1="60" x2="600" y2="60" class="grid-line" />
    <line x1="0" y1="110" x2="600" y2="110" class="grid-line" />
    <polyline v-if="memPath" :points="memPath" class="line mem" />
    <polyline v-if="cpuPath" :points="cpuPath" class="line cpu" />
  </svg>
</template>

<script setup>
defineProps({
  cpuPath: { type: String, default: '' },
  memPath: { type: String, default: '' },
  label: { type: String, default: '趋势图' },
})
</script>

<style scoped>
.mini-spark { width: 100%; height: 100%; display: block; }
.grid-line {
  stroke: var(--el-border-color-lighter);
  stroke-width: 1;
  vector-effect: non-scaling-stroke;
  stroke-dasharray: 3 4;
}
.line {
  fill: none;
  stroke-width: 2;
  vector-effect: non-scaling-stroke;
  stroke-linejoin: round;
  stroke-linecap: round;
}
.line.cpu { stroke: var(--chart-cpu); }
.line.mem { stroke: var(--chart-mem); }
</style>
