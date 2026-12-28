<script lang="ts">
  import {mountControls} from '../lib/device.svelte';
  let {maintenance}: {maintenance:boolean} = $props();
</script>
{#if maintenance}
  <div class="hp" use:mountControls={['firmware','diagnostic']}></div>
{:else}
  <div class="hp" use:mountControls={['runtime','network']}></div>
  <section class="card card-pad">
    <h2>Wi-Fi 配网</h2>
    <p>扫描附近的 2.4 GHz 网络或手动输入名称。也可以用 USB 串口助手配网。</p>
    <a class="btn primary" href="/setup">打开配网页</a>
  </section>
  <div class="hp" use:mountControls={['wifiSec','supportFoot']}></div>
{/if}
