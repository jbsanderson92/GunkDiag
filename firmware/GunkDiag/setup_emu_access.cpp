/*
 * GunkDiag(TM) - Unified "Set-Up Emu & Access" Provisioning Hub (XP -> Win11)
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */
#include "setup_emu_access.h"

#include "board_hal.h"
#include "boot_handoff.h"
#include "backup_store.h"
#include "display_hw.h"
#include "games/game_boot.h"
#include "sd_card_suite.h"
#include "sec_nvs_provision.h"
#include "sec_vault.h"
#include "ssa_record_types.h"

#include <FS.h>
#include <SD_MMC.h>
#include <WiFi.h>
#include "esp_wifi.h"
#include "esp_http_server.h"
#include "esp_https_server.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include <esp_heap_caps.h>

#if __has_include(<rom/miniz.h>)
  #include <rom/miniz.h>
#elif __has_include(<miniz.h>)
  #include <miniz.h>
#endif

#if defined(SOC_USB_OTG_SUPPORTED) && SOC_USB_OTG_SUPPORTED && \
    defined(CONFIG_TINYUSB_ENABLED) && CONFIG_TINYUSB_ENABLED && \
    defined(CONFIG_TINYUSB_MSC_ENABLED) && CONFIG_TINYUSB_MSC_ENABLED
  #define GD_SETUP_MSC_OK 1
  #include <USB.h>
  #include <USBMSC.h>
#else
  #define GD_SETUP_MSC_OK 0
#endif

#include <atomic>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

namespace {

// =============================================================================
// 1. Windows XP SP2/SP3 -> Windows 11 Pure Inbox EXTRACT.BAT (cscript //E:JScript)
//    Zero PowerShell, Zero .NET, Zero external tools — uses only WSH JScript,
//    Scripting.FileSystemObject, ADODB.Stream, and Shell.Application!
// =============================================================================
static const char kXpToWin11ExtractBat[] =
"@if (@X)==(@Y) @end /* --- GunkDiag XP-to-Win11 Universal Setup Extractor ---\r\n"
"@echo off\r\n"
"title GunkDiag Set-Up Emu ^& Access (Windows XP - Win11)\r\n"
"echo ==============================================================\r\n"
"echo   GunkDiag Set-Up Emu ^& Access - Universal Extractor\r\n"
"echo   Compatible with Windows XP SP2/SP3, Win7, Win10 ^& Win11\r\n"
"echo ==============================================================\r\n"
"cscript //NoLogo //E:JScript \"%~f0\" \"%~dp0\"\r\n"
"echo.\r\n"
"pause\r\n"
"goto :eof\r\n"
"*/\r\n"
"var fso = new ActiveXObject('Scripting.FileSystemObject');\r\n"
"var sh  = new ActiveXObject('WScript.Shell');\r\n"
"var outRoot = WScript.Arguments.Length > 0 ? WScript.Arguments(0) : '.\\\\';\r\n"
"if (outRoot.charAt(outRoot.length - 1) != '\\\\') outRoot += '\\\\';\r\n"
"\r\n"
"function ensureDir(p) { if (!fso.FolderExists(p)) { try { fso.CreateFolder(p); } catch(e){} } }\r\n"
"function readSlice(path, offset, length) {\r\n"
"  var st = new ActiveXObject('ADODB.Stream');\r\n"
"  st.Type = 1; st.Open(); st.LoadFromFile(path);\r\n"
"  if (offset >= st.Size) { st.Close(); return null; }\r\n"
"  st.Position = offset;\r\n"
"  var n = (offset + length > st.Size) ? (st.Size - offset) : length;\r\n"
"  var d = st.Read(n); st.Close(); return d;\r\n"
"}\r\n"
"function writeBin(path, bytes) {\r\n"
"  if (!bytes) return false;\r\n"
"  var st = new ActiveXObject('ADODB.Stream');\r\n"
"  st.Type = 1; st.Open(); st.Write(bytes); st.SaveToFile(path, 2); st.Close();\r\n"
"  return true;\r\n"
"}\r\n"
"function getFreeMb(drvPath) {\r\n"
"  try { var d = fso.GetDrive(fso.GetDriveName(drvPath)); return Math.floor(d.FreeSpace / (1024*1024)); }\r\n"
"  catch(e) { return 0; }\r\n"
"}\r\n"
"\r\n"
"var roots = [\r\n"
"  outRoot,\r\n"
"  'C:\\\\TIS2000',\r\n"
"  'C:\\\\Program Files\\\\GlobalTIS',\r\n"
"  'C:\\\\Program Files (x86)\\\\GlobalTIS',\r\n"
"  'C:\\\\Program Files\\\\General Motors\\\\Tech2Win',\r\n"
"  'C:\\\\Program Files (x86)\\\\General Motors\\\\Tech2Win',\r\n"
"  'C:\\\\Documents and Settings\\\\All Users\\\\Application Data\\\\GM\\\\Tech2Win\\\\pcmcia',\r\n"
"  'C:\\\\ProgramData\\\\GM\\\\Tech2Win\\\\pcmcia',\r\n"
"  sh.ExpandEnvironmentStrings('%USERPROFILE%') + '\\\\Desktop',\r\n"
"  sh.ExpandEnvironmentStrings('%USERPROFILE%') + '\\\\Downloads'\r\n"
"];\r\n"
"\r\n"
"var foundDll = '', foundCard = '', foundEprom = '', foundVault = '';\r\n"
"function scanFolder(dir, depth) {\r\n"
"  if (depth > 4 || !fso.FolderExists(dir)) return;\r\n"
"  var fld; try { fld = fso.GetFolder(dir); } catch(e) { return; }\r\n"
"  var fc = new Enumerator(fld.Files);\r\n"
"  for (; !fc.atEnd(); fc.moveNext()) {\r\n"
"    var f = fc.item(); var nm = f.Name.toLowerCase(); var sz = f.Size;\r\n"
"    if (f.Path.toLowerCase().indexOf(outRoot.toLowerCase() + 'tech2\\\\') == 0) continue;\r\n"
"    if (!foundVault && (nm == 'sec_vault.bin' || nm == 'vault.bin' || nm == 'sec_tables.bin') && sz >= 700 && sz <= 65536) foundVault = f.Path;\r\n"
"    if (!foundDll && (nm == 'dllsecurity.dll' || nm.indexOf('dllsec') >= 0) && sz >= 9984 && sz <= 8388608) foundDll = f.Path;\r\n"
"    if (!foundEprom && nm == 'eprom.bin' && sz >= 131072 && sz <= 4194304) foundEprom = f.Path;\r\n"
"    if (!foundCard && nm.slice(-4) == '.bin' && sz == 33554432) foundCard = f.Path;\r\n"
"    if (!foundDll && nm.slice(-4) == '.jar' && (nm.indexOf('sec') >= 0 || nm.indexOf('tis') >= 0) && sz < 16777216) {\r\n"
"      try {\r\n"
"        var tmpZip = sh.ExpandEnvironmentStrings('%TEMP%') + '\\\\gd_jar_' + Math.floor(Math.random()*99999) + '.zip';\r\n"
"        var tmpOut = tmpZip + '_d'; ensureDir(tmpOut);\r\n"
"        fso.CopyFile(f.Path, tmpZip, true);\r\n"
"        var sa = new ActiveXObject('Shell.Application');\r\n"
"        sa.NameSpace(tmpOut).CopyHere(sa.NameSpace(tmpZip).Items(), 20);\r\n"
"        scanFolder(tmpOut, 2);\r\n"
"      } catch(e) {}\r\n"
"    }\r\n"
"  }\r\n"
"  var sc = new Enumerator(fld.SubFolders);\r\n"
"  for (; !sc.atEnd(); sc.moveNext()) { scanFolder(sc.item().Path, depth + 1); }\r\n"
"}\r\n"
"\r\n"
"WScript.Echo('Scanning PC for TIS2000 / GlobalTIS / Tech2Win files...');\r\n"
"for (var i = 0; i < roots.length; i++) scanFolder(roots[i], 0);\r\n"
"var freeMb = getFreeMb(outRoot);\r\n"
"WScript.Echo('Target USB Drive: ' + outRoot + ' (' + freeMb + ' MB free)');\r\n"
"var copiedAny = 0;\r\n"
"\r\n"
"if (foundVault && foundVault.toLowerCase() != (outRoot + 'vault.bin').toLowerCase()) {\r\n"
"  WScript.Echo('[+] Copying Security Vault: ' + foundVault);\r\n"
"  fso.CopyFile(foundVault, outRoot + 'VAULT.BIN', true); copiedAny++;\r\n"
"}\r\n"
"if (foundDll) {\r\n"
"  WScript.Echo('[+] Copying $27 Security Library: ' + foundDll);\r\n"
"  fso.CopyFile(foundDll, outRoot + 'DLLSEC.DLL', true); copiedAny++;\r\n"
"}\r\n"
"if (foundCard) {\r\n"
"  WScript.Echo('[+] Extracting 68K + 193-Channel + SSA Slices from 32MB Card: ' + foundCard);\r\n"
"  writeBin(outRoot + 'SL68K.BIN', readSlice(foundCard, 0x0050AD66, 66));\r\n"
"  writeBin(outRoot + 'SLCHAN.BIN', readSlice(foundCard, 0x005D28FE, 193 * 52));\r\n"
"  writeBin(outRoot + 'SLSSA.BIN', readSlice(foundCard, 0x01FD0000, 131072));\r\n"
"  copiedAny++;\r\n"
"  if (freeMb >= 40) {\r\n"
"    ensureDir(outRoot + 'tech2');\r\n"
"    WScript.Echo('[+] MicroSD detected (>=40MB free) -> Streaming full 32MB tech2.bin into \\\\tech2\\\\tech2.bin...');\r\n"
"    fso.CopyFile(foundCard, outRoot + 'tech2\\\\tech2.bin', true);\r\n"
"  }\r\n"
"}\r\n"
"if (foundEprom && freeMb >= 8) {\r\n"
"  ensureDir(outRoot + 'tech2');\r\n"
"  WScript.Echo('[+] Copying Tech 2 Boot EPROM into \\\\tech2\\\\eprom.bin...');\r\n"
"  fso.CopyFile(foundEprom, outRoot + 'tech2\\\\eprom.bin', true);\r\n"
"  copiedAny++;\r\n"
"}\r\n"
"if (copiedAny > 0) {\r\n"
"  var tf = fso.CreateTextFile(outRoot + 'READY.TXT', true);\r\n"
"  tf.WriteLine('GUNKDIAG_SETUP_READY'); tf.Close();\r\n"
"  WScript.Echo('[SUCCESS] Provisioning files staged! GunkDiag will now build internal sec_nvs.');\r\n"
"} else {\r\n"
"  WScript.Echo('[NOTE] No TIS/Tech2Win files auto-found. Drag dllsecurity.dll or tech2.bin onto ' + outRoot + ' manually.');\r\n"
"}\r\n";

static const char kSetupReadmeTxt[] =
"GunkDiag - Set-Up Emu & Access (Windows XP SP2/SP3 -> Windows 11)\r\n"
"=================================================================\r\n"
"1. Double-click EXTRACT.BAT on any Windows XP, Win7, Win10, or Win11 PC.\r\n"
"   (Uses pure built-in Windows WSH JScript - NO PowerShell or .NET needed!)\r\n"
"2. Or manually drag dllsecurity.dll, sec_vault.bin, or 32MB tech2.bin here.\r\n"
"   - If MicroSD is inserted, 32MB tech2.bin + eprom.bin copy to \\tech2\\.\r\n"
"   - If NO MicroSD is inserted, $27 tables & channels save to internal sec_nvs.\r\n"
"3. Tap [ BUILD NVS & FINISH ] on the GunkDiag touchscreen when copying completes.\r\n";

// Valid ECDSA P-256 X.509 certificate & private key for https://192.168.4.1 (Port 443)
static const char kSelfSignedCertPem[] =
"-----BEGIN CERTIFICATE-----\n"
"MIIBMTCB2aADAgECAgZHRBkhaEEwCgYIKoZIzj0EAwIwFjEUMBIGA1UEAwwLMTky\n"
"LjE2OC40LjEwHhcNMjUwMTAxMDAwMDAwWhcNMzQxMjMwMDAwMDAwWjAWMRQwEgYD\n"
"VQQDDAsxOTIuMTY4LjQuMTBZMBMGByqGSM49AgEGCCqGSM49AwEHA0IABOEJ4Xg4\n"
"5/uQtfs38A0t0CmlQLawJoN6pB0cXE8LvQFOGtLi6mrN9/IHeZ+c5+uUBqAS81m8\n"
"RGGoIWdr5p5NfwWjEzARMA8GA1UdEQQIMAaHBMCoBAEwCgYIKoZIzj0EAwIDRwAw\n"
"RAIgcDTHuS32lQdgo4aP8Q19YszaYa0qfKQ3NLMuukwwj/ECICSTg8v//4Di4Jh6\n"
"AIUoVdaKcVIC3J+OnBgX6hFHzqEA\n"
"-----END CERTIFICATE-----\n";

static const char kSelfSignedKeyPem[] =
"-----BEGIN EC PRIVATE KEY-----\n"
"MHcCAQEEINCIuOCmS2k5d3f/TjISxaLCNFfxe+Id2qMRxfneMJUOoAoGCCqGSM49\n"
"AwEHoUQDQgAE4QnheDjn+5C1+zfwDS3QKaVAtrAmg3qkHRxcTwu9AU4a0uLqas33\n"
"8gd5n5zn65QGoBLzWbxEYaghZ2vmnk1/BQ==\n"
"-----END EC PRIVATE KEY-----\n";

// =============================================================================
// 2. HTML 4.01 + ES3 Legacy Page (Windows XP / IE6-8) vs Modern Drag-and-Drop Page
// =============================================================================
static const char kHtmlXpLegacy[] =
"<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 4.01 Transitional//EN\">\r\n"
"<html><head><meta http-equiv=\"Content-Type\" content=\"text/html; charset=utf-8\">\r\n"
"<title>GunkDiag Set-Up Emu &amp; Access (XP Mode)</title>\r\n"
"<style type=\"text/css\">\r\n"
"body{background:#11161b;color:#e6eef4;font-family:Tahoma,Arial,sans-serif;margin:18px;}\r\n"
".box{background:#1a222a;border:1px solid #2e8b57;padding:16px;max-width:560px;}\r\n"
"h2{color:#35d07f;margin-top:0;} .btn{background:#158046;color:#fff;border:1px solid #45e08f;padding:8px 18px;font-weight:bold;cursor:pointer;}\r\n"
"</style></head><body><div class=\"box\">\r\n"
"<h2>GunkDiag Set-Up Emu &amp; Access</h2>\r\n"
"<p><b>Windows XP / Classic Browser Mode Active</b> &mdash; Zero-SD Internal NVS + Auto-SD Streaming</p>\r\n"
"<form method=\"POST\" action=\"/api/setup_upload\" enctype=\"multipart/form-data\" onsubmit=\"document.getElementById('st').innerHTML='Uploading &amp; building sec_nvs... Please wait (do not close window).';\">\r\n"
"<p>Select <b>32 MB Card .bin</b> (e.g. <b>Saab 148.bin</b> / <b>tech2.bin</b>), <b>eprom.bin</b>, <b>dllsecurity.dll</b>, <b>.jar</b>, or <b>sec_vault.bin</b>:</p>\r\n"
"<p><input type=\"file\" name=\"file\" size=\"42\"></p>\r\n"
"<p><input type=\"submit\" class=\"btn\" value=\"Upload &amp; Provision GunkDiag\"></p>\r\n"
"</form><p id=\"st\"></p></div></body></html>\r\n";

static const char kHtmlModern[] =
"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
"<title>GunkDiag Set-Up Emu &amp; Access</title><style>\n"
"body{background:#0e1318;color:#e8f0f6;font-family:system-ui,-apple-system,Segoe UI,sans-serif;margin:0;padding:24px;display:flex;justify-content:center}\n"
".card{background:#161e26;border:1px solid #263442;border-radius:10px;padding:22px;max-width:600px;width:100%;box-shadow:0 8px 28px rgba(0,0,0,.45)}\n"
"h2{margin:0 0 6px;color:#34d37e;font-size:21px}.sub{color:#96a8b8;font-size:13px;margin-bottom:16px}\n"
".drop{border:2px dashed #2e8b57;border-radius:8px;padding:28px 16px;text-align:center;background:#10171d;cursor:pointer;transition:.15s}\n"
".drop.over{background:#14291e;border-color:#48f098}\n"
".bar{height:14px;background:#0c1014;border-radius:7px;overflow:hidden;margin-top:14px;border:1px solid #283644}\n"
".fill{height:100%;width:0%;background:#1db964;transition:width .08s}\n"
".stat{margin-top:7px;font-size:12.5px;color:#8fe6b8;font-family:ui-monospace,Consolas,monospace;min-height:18px}\n"
".log{margin-top:10px;font-family:ui-monospace,Consolas,monospace;font-size:12.5px;background:#0b0f13;padding:10px;border-radius:6px;color:#b8d8c6;min-height:54px;white-space:pre-wrap}\n"
"</style></head><body><div class=\"card\">\n"
"<h2>GunkDiag Set-Up Emu &amp; Access</h2>\n"
"<div class=\"sub\">Stream any 32 MB PCMCIA card image (<b>Saab 148.bin</b>, <b>148.000.bin</b>, <b>tech2.bin</b>), <b>eprom.bin</b>, <b>dllsecurity.dll</b>, <b>.jar</b>, or <b>sec_vault.bin</b> &rarr; Internal <code>sec_nvs</code> + MicroSD <code>/tech2/</code></div>\n"
"<div id=\"dz\" class=\"drop\" onclick=\"document.getElementById('fi').click()\"><b>Drag &amp; Drop Files Here</b><br><span style=\"font-size:12px;color:#8fa3b4\">or tap to browse (256 KB auto-retry chunked transfer for 32 MB card images)</span></div>\n"
"<input id=\"fi\" type=\"file\" multiple style=\"display:none\">\n"
"<div class=\"bar\"><div id=\"bf\" class=\"fill\"></div></div>\n"
"<div id=\"st\" class=\"stat\">Idle</div>\n"
"<div id=\"lg\" class=\"log\">Ready. Connected to GunkDiag ESP32-P4.</div>\n"
"</div><script>\n"
"const dz=document.getElementById('dz'),fi=document.getElementById('fi'),bf=document.getElementById('bf'),st=document.getElementById('st'),lg=document.getElementById('lg');\n"
"const CHUNK=262144,THRESH=524288;\n"
"dz.ondragover=e=>{e.preventDefault();dz.classList.add('over');};\n"
"dz.ondragleave=()=>dz.classList.remove('over');\n"
"dz.ondrop=e=>{e.preventDefault();dz.classList.remove('over');runFiles(e.dataTransfer.files);};\n"
"fi.onchange=e=>runFiles(e.target.files);\n"
"const sleep=ms=>new Promise(r=>setTimeout(r,ms));\n"
"function postBlob(url,blob,timeoutMs,onProg){\n"
"  return new Promise((resolve,reject)=>{\n"
"    const x=new XMLHttpRequest();\n"
"    x.open('POST',url,true);\n"
"    x.timeout=timeoutMs;\n"
"    if(onProg)x.upload.onprogress=onProg;\n"
"    x.onload=()=>{\n"
"      if(x.status>=200&&x.status<300)resolve(x.responseText||'OK');\n"
"      else reject({retry:x.status>=500||x.status===0,msg:(x.responseText||'').trim()||('HTTP '+x.status)});\n"
"    };\n"
"    x.ontimeout=()=>reject({retry:true,msg:'Chunk timeout (60s)'});\n"
"    x.onerror=()=>reject({retry:true,msg:(x.responseText||'').trim()||'Network / Wi-Fi link drop'});\n"
"    x.send(blob);\n"
"  });\n"
"}\n"
"async function uploadChunked(f){\n"
"  const total=f.size,t0=performance.now();\n"
"  let off=0,lastResp='';\n"
"  while(off<total){\n"
"    const end=Math.min(off+CHUNK,total),fin=(end>=total)?1:0;\n"
"    const slice=f.slice(off,end);\n"
"    const url='/api/setup_chunk?name='+encodeURIComponent(f.name)+'&offset='+off+'&total='+total+'&final='+fin;\n"
"    let ok=false,errMsg='';\n"
"    for(let att=1;att<=4;att++){\n"
"      try{\n"
"        lastResp=await postBlob(url,slice,60000,e=>{\n"
"          if(!e.lengthComputable)return;\n"
"          const done=Math.min(total,off+e.loaded);\n"
"          const pct=((done*100)/total);\n"
"          const sec=Math.max(0.1,(performance.now()-t0)/1000);\n"
"          const kbs=(done/1024)/sec;\n"
"          bf.style.width=pct.toFixed(1)+'%';\n"
"          st.textContent=f.name+': '+pct.toFixed(1)+'%  ('+(done/1048576).toFixed(2)+' / '+(total/1048576).toFixed(2)+' MB @ '+kbs.toFixed(0)+' KB/s)';\n"
"        });\n"
"        ok=true;break;\n"
"      }catch(er){\n"
"        errMsg=(er&&er.msg)?er.msg:String(er);\n"
"        if(!er||!er.retry||att===4)break;\n"
"        st.textContent='Wi-Fi retry '+att+'/3 at '+(off/1048576).toFixed(2)+' MB ('+errMsg+')...';\n"
"        await sleep(650*att);\n"
"      }\n"
"    }\n"
"    if(!ok)throw new Error(errMsg||'Chunk upload failed');\n"
"    off=end;\n"
"  }\n"
"  bf.style.width='100%';\n"
"  const totSec=Math.max(0.1,(performance.now()-t0)/1000);\n"
"  st.textContent='Completed '+f.name+' ('+(total/1048576).toFixed(2)+' MB in '+totSec.toFixed(1)+'s, '+((total/1024)/totSec).toFixed(0)+' KB/s)';\n"
"  return lastResp;\n"
"}\n"
"async function uploadSingle(f){\n"
"  const total=Math.max(1,f.size),t0=performance.now();\n"
"  const url='/api/setup_upload?name='+encodeURIComponent(f.name);\n"
"  let lastErr='';\n"
"  for(let att=1;att<=3;att++){\n"
"    try{\n"
"      const resp=await postBlob(url,f,0,e=>{\n"
"        if(!e.lengthComputable)return;\n"
"        const pct=(e.loaded*100)/total;\n"
"        const kbs=(e.loaded/1024)/Math.max(0.1,(performance.now()-t0)/1000);\n"
"        bf.style.width=pct.toFixed(1)+'%';\n"
"        st.textContent=f.name+': '+pct.toFixed(1)+'% ('+(e.loaded/1024).toFixed(1)+' KB @ '+kbs.toFixed(0)+' KB/s)';\n"
"      });\n"
"      bf.style.width='100%';\n"
"      st.textContent='Completed '+f.name;\n"
"      return resp;\n"
"    }catch(er){\n"
"      lastErr=(er&&er.msg)?er.msg:String(er);\n"
"      if(!er||!er.retry||att===3)break;\n"
"      await sleep(600*att);\n"
"    }\n"
"  }\n"
"  throw new Error(lastErr||'Upload failed');\n"
"}\n"
"async function runFiles(files){\n"
"  for(let i=0;i<files.length;i++){\n"
"    const f=files[i];\n"
"    bf.style.width='0%';\n"
"    lg.textContent+='\\n>> Uploading '+f.name+' ('+(f.size>=1048576?(f.size/1048576).toFixed(2)+' MB':(f.size/1024).toFixed(1)+' KB')+')...';\n"
"    try{\n"
"      const res=(f.size>THRESH)?await uploadChunked(f):await uploadSingle(f);\n"
"      lg.textContent+='\\n'+res;\n"
"    }catch(e){\n"
"      st.textContent='Error on '+f.name+': '+e.message;\n"
"      lg.textContent+='\\n[ERROR] '+f.name+': '+e.message;\n"
"    }\n"
"  }\n"
"}\n"
"</script></body></html>\n";

bool isLegacyXpUserAgent(const char* ua) {
  if (!ua || !*ua) return false;
  return (strstr(ua, "MSIE 6") != nullptr ||
          strstr(ua, "MSIE 7") != nullptr ||
          strstr(ua, "MSIE 8") != nullptr ||
          strstr(ua, "Windows NT 5.1") != nullptr ||
          strstr(ua, "Windows NT 5.2") != nullptr);
}

// =============================================================================
// 3. Streaming 16 KB Upload Extractor (tech2.bin + .dll + .jar miniz -> sec_nvs + SD)
// =============================================================================
struct StreamProvisionState {
  bool               haveExtTables;
  uint8_t            extTables[SEC_EXT_TABLES_BYTES];
  bool               have68k;
  uint8_t            solver68k[SEC_TECH2_68K_LEN];
  uint16_t           channelCount;
  SecVaultChannelRec channels[SEC_TECH2_CH_COUNT];
  bool               haveSsa;
  uint8_t            ssa714[714];
  bool               directVaultSaved;
  uint32_t           filesProcessed;
  char               lastSummary[96];
};

StreamProvisionState* s_prov = nullptr;
volatile uint32_t     s_webBytesRx = 0;
char                  s_webActiveFile[48] = "Waiting for browser...";

void decodeRawChannelTable(const uint8_t* rawTable, StreamProvisionState& st) {
  for (size_t i = 0U; i < SEC_TECH2_CH_COUNT; ++i) {
    const uint8_t* r = rawTable + (i * SEC_TECH2_CH_STRIDE);
    st.channels[i].reqId     = static_cast<uint16_t>((static_cast<uint16_t>(r[0x12]) << 8U) | r[0x13]);
    st.channels[i].respId    = static_cast<uint16_t>((static_cast<uint16_t>(r[0x1A]) << 8U) | r[0x1B]);
    st.channels[i].reqLevel  = r[0x1D];
    st.channels[i].keyLevel  = r[0x1E];
    st.channels[i].secAlgoId = static_cast<uint16_t>((static_cast<uint16_t>(r[0x24]) << 8U) | r[0x25]);
  }
  st.channelCount = static_cast<uint16_t>(SEC_TECH2_CH_COUNT);
}

void inspectMemoryArtifact(const uint8_t* buf, size_t len, StreamProvisionState& st) {
  if (!buf || len == 0U) return;

  // Direct SCV1 vault or 9,984 B step tables
  if (len >= sizeof(SecVaultHeader)) {
    uint32_t mg = 0U;
    memcpy(&mg, buf, 4U);
    if (mg == SEC_VAULT_MAGIC) {
      if (secVaultImportBufferToNvs(buf, len, st.lastSummary, sizeof(st.lastSummary))) {
        st.directVaultSaved = true;
        return;
      }
    }
  }
  if (!st.haveExtTables && len >= SEC_EXT_TABLES_BYTES) {
    size_t off = 0U;
    if (secFindContiguousStepTables9984(buf, len, off)) {
      memcpy(st.extTables, buf + off, SEC_EXT_TABLES_BYTES);
      st.haveExtTables = true;
    }
  }
  if (!st.haveSsa && len >= 714U) {
    for (size_t off = 0U; off + 714U <= len; off += 2U) {
      if (secVaultIsSsaAuthorized(buf + off)) {
        memcpy(st.ssa714, buf + off, 714U);
        st.haveSsa = true;
        break;
      }
    }
  }

  // Check if buffer is a .jar / .zip archive ("PK\x03\x04") -> inflate entries via ROM miniz tinfl!
  if (!st.haveExtTables && len >= 32U &&
      buf[0] == 'P' && buf[1] == 'K' && buf[2] == 0x03U && buf[3] == 0x04U) {
    size_t pos = 0U;
    while (pos + 30U <= len && !st.haveExtTables) {
      if (!(buf[pos] == 'P' && buf[pos + 1] == 'K' && buf[pos + 2] == 0x03U && buf[pos + 3] == 0x04U)) {
        break;
      }
      const uint16_t method  = static_cast<uint16_t>(buf[pos + 8] | (buf[pos + 9] << 8));
      const uint32_t compSz  = static_cast<uint32_t>(buf[pos + 18]) | (static_cast<uint32_t>(buf[pos + 19]) << 8) |
                               (static_cast<uint32_t>(buf[pos + 20]) << 16) | (static_cast<uint32_t>(buf[pos + 21]) << 24);
      const uint32_t uncompSz= static_cast<uint32_t>(buf[pos + 22]) | (static_cast<uint32_t>(buf[pos + 23]) << 8) |
                               (static_cast<uint32_t>(buf[pos + 24]) << 16) | (static_cast<uint32_t>(buf[pos + 25]) << 24);
      const uint16_t fnLen   = static_cast<uint16_t>(buf[pos + 26] | (buf[pos + 27] << 8));
      const uint16_t exLen   = static_cast<uint16_t>(buf[pos + 28] | (buf[pos + 29] << 8));
      const size_t dataOff   = pos + 30U + fnLen + exLen;
      if (dataOff + compSz > len) break;

      if (uncompSz >= SEC_EXT_TABLES_BYTES && uncompSz <= (2UL * 1024UL * 1024UL)) {
        if (method == 0U && compSz == uncompSz) {
          size_t toff = 0U;
          if (secFindContiguousStepTables9984(buf + dataOff, uncompSz, toff)) {
            memcpy(st.extTables, buf + dataOff + toff, SEC_EXT_TABLES_BYTES);
            st.haveExtTables = true;
          }
        } else if (method == 8U && compSz > 0U) {
          uint8_t* outMem = static_cast<uint8_t*>(heap_caps_malloc(uncompSz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
          if (outMem) {
            const size_t decSz = tinfl_decompress_mem_to_mem(outMem, uncompSz, buf + dataOff, compSz, 0);
            if (decSz != TINFL_DECOMPRESS_MEM_TO_MEM_FAILED && decSz >= SEC_EXT_TABLES_BYTES) {
              size_t toff = 0U;
              if (secFindContiguousStepTables9984(outMem, decSz, toff)) {
                memcpy(st.extTables, outMem + toff, SEC_EXT_TABLES_BYTES);
                st.haveExtTables = true;
              }
            }
            heap_caps_free(outMem);
          }
        }
      }
      pos = dataOff + compSz;
      yield();
    }
  }
}

bool commitAccumulatedToSecNvs(StreamProvisionState& st, char* outMsg, size_t outCap) {
  if (st.directVaultSaved) {
    if (outMsg && outCap) snprintf(outMsg, outCap, "%s", st.lastSummary[0] ? st.lastSummary : "SCV1 Vault saved to sec_nvs!");
    return true;
  }
  if (st.haveExtTables || st.haveSsa || st.have68k || st.channelCount > 0U) {
    return secVaultAssembleAndSaveToNvs(
        st.haveExtTables ? st.extTables : nullptr,
        st.haveSsa       ? st.ssa714    : nullptr,
        st.have68k       ? st.solver68k : nullptr,
        (st.channelCount > 0U) ? st.channels : nullptr,
        st.channelCount,
        outMsg, outCap);
  }
  if (outMsg && outCap) snprintf(outMsg, outCap, "No $27 tables or Tech2 security slice detected in upload.");
  return false;
}

void urlDecodeFileName(const char* raw, char* dst, size_t cap) {
  if (!dst || cap == 0U) return;
  char tmp[128];
  size_t w = 0U;
  for (size_t i = 0U; raw && raw[i] && w + 1U < sizeof(tmp); ++i) {
    if (raw[i] == '%' && isxdigit(static_cast<unsigned char>(raw[i + 1])) &&
        isxdigit(static_cast<unsigned char>(raw[i + 2]))) {
      char hx[3] = { raw[i + 1], raw[i + 2], 0 };
      tmp[w++] = static_cast<char>(strtol(hx, nullptr, 16));
      i += 2U;
    } else if (raw[i] == '+') {
      tmp[w++] = ' ';
    } else {
      tmp[w++] = raw[i];
    }
  }
  tmp[w] = '\0';

  // Strip any client path prefix ("C:\...\Saab 148.bin" -> "Saab 148.bin") and sanitize
  const char* base = tmp;
  for (const char* p = tmp; *p; ++p) {
    if (*p == '/' || *p == '\\') base = p + 1;
  }
  while (*base == ' ' || *base == '.') ++base;

  size_t outW = 0U;
  for (size_t i = 0U; base[i] && outW + 1U < cap; ++i) {
    const unsigned char uc = static_cast<unsigned char>(base[i]);
    if (uc < 0x20U || uc == 0x7FU || strchr("\\/:*?\"<>|", static_cast<int>(uc)) != nullptr) {
      dst[outW++] = '_';
    } else {
      dst[outW++] = static_cast<char>(uc);
    }
  }
  while (outW > 0U && dst[outW - 1U] == ' ') --outW;
  dst[outW] = '\0';
  if (dst[0] == '\0') {
    strncpy(dst, "upload.bin", cap - 1U);
    dst[cap - 1U] = '\0';
  }
}

bool hasFileExtCi(const char* fname, const char* ext) {
  if (!fname || !ext) return false;
  const size_t n = strlen(fname), m = strlen(ext);
  return (n >= m) && (strcasecmp(fname + n - m, ext) == 0);
}

bool containsTokenCi(const char* hay, const char* needle) {
  if (!hay || !needle || !*needle) return false;
  const size_t nLen = strlen(needle);
  for (const char* p = hay; *p; ++p) {
    if (strncasecmp(p, needle, nLen) == 0) return true;
  }
  return false;
}

void classifySetupTarget(const char* fname, uint64_t declaredBytes, bool& outIsCard, bool& outIsEprom) {
  outIsCard  = false;
  outIsEprom = false;
  if (!fname || !fname[0]) return;
  const bool isBin = hasFileExtCi(fname, ".bin");
  if (!isBin) return;

  if (strcasecmp(fname, "eprom.bin") == 0 ||
      (containsTokenCi(fname, "eprom") &&
       (declaredBytes == 0ULL || (declaredBytes >= 131072ULL && declaredBytes <= 4194304ULL)))) {
    outIsEprom = true;
    return;
  }

  const bool nameLooksCard =
      (strcasecmp(fname, "tech2.bin") == 0) ||
      containsTokenCi(fname, "tech2") ||
      containsTokenCi(fname, "148") ||
      containsTokenCi(fname, "146") ||
      containsTokenCi(fname, "saab") ||
      containsTokenCi(fname, "card");

  // Accept ANY .bin file whose total length is 33,554,432 bytes (32 MiB) or >= 30 MB,
  // OR whose filename contains tech2 / 148 / 146 / saab / card with size >= 16 MB (or unknown multipart size)
  if (declaredBytes == 33554432ULL ||
      declaredBytes >= 30000000ULL ||
      (nameLooksCard && (declaredBytes == 0ULL || declaredBytes >= 16777216ULL))) {
    outIsCard = true;
  }
}

static constexpr size_t kSdStageBufBytes = 65536U; // 64 KB aligned PSRAM write staging buffer
static constexpr size_t kNetRecvBytes    = 16384U; // 16 KB network recv buffer
static constexpr uint32_t kTech2CardBytes = 33554432UL;
static constexpr uint32_t kChTableBytes   = SEC_TECH2_CH_COUNT * SEC_TECH2_CH_STRIDE;
static constexpr size_t   kSsaWindowBase  = 0x01FD0000UL;
static constexpr size_t   kSsaWindowBytes = 131072U;

esp_err_t sendHttpTextError(httpd_req_t* req, const char* statusStr, const char* msg) {
  if (s_prov && msg) {
    snprintf(s_prov->lastSummary, sizeof(s_prov->lastSummary), "[ERR] %s", msg);
  }
  httpd_resp_set_status(req, statusStr ? statusStr : "500 Internal Server Error");
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  return httpd_resp_send(req, msg ? msg : "Upload error", HTTPD_RESP_USE_STRLEN);
}

void boostUploadSocketTimeouts(httpd_req_t* req, int timeoutSec) {
  const int sock = httpd_req_to_sockfd(req);
  if (sock >= 0) {
    struct timeval tv{};
    tv.tv_sec  = timeoutSec;
    tv.tv_usec = 0;
    (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  }
}

void captureCardSecuritySlices(const uint8_t* dataPtr, size_t dataLen, size_t payloadOffset,
                               uint8_t* rawChBuf, uint8_t* ssaWin) {
  if (!s_prov || !dataPtr || dataLen == 0U) return;
  const size_t s0 = payloadOffset;
  const size_t s1 = payloadOffset + dataLen;
  // 1. 68K solver @ 0x0050AD66 (66 B)
  if (s1 > SEC_TECH2_68K_OFFSET && s0 < (SEC_TECH2_68K_OFFSET + SEC_TECH2_68K_LEN)) {
    const size_t a = (s0 > SEC_TECH2_68K_OFFSET) ? s0 : SEC_TECH2_68K_OFFSET;
    const size_t b = (s1 < (SEC_TECH2_68K_OFFSET + SEC_TECH2_68K_LEN)) ? s1 : (SEC_TECH2_68K_OFFSET + SEC_TECH2_68K_LEN);
    memcpy(s_prov->solver68k + (a - SEC_TECH2_68K_OFFSET), dataPtr + (a - s0), b - a);
    if (b == (SEC_TECH2_68K_OFFSET + SEC_TECH2_68K_LEN)) s_prov->have68k = true;
  }
  // 2. 193-channel table @ 0x005D28FE
  if (rawChBuf && s1 > SEC_TECH2_CH_OFFSET && s0 < (SEC_TECH2_CH_OFFSET + kChTableBytes)) {
    const size_t a = (s0 > SEC_TECH2_CH_OFFSET) ? s0 : SEC_TECH2_CH_OFFSET;
    const size_t b = (s1 < (SEC_TECH2_CH_OFFSET + kChTableBytes)) ? s1 : (SEC_TECH2_CH_OFFSET + kChTableBytes);
    memcpy(rawChBuf + (a - SEC_TECH2_CH_OFFSET), dataPtr + (a - s0), b - a);
    if (b == (SEC_TECH2_CH_OFFSET + kChTableBytes)) decodeRawChannelTable(rawChBuf, *s_prov);
  }
  // 3. SSA window @ 0x01FD0000..0x01FF0000
  if (ssaWin && s1 > kSsaWindowBase && s0 < (kSsaWindowBase + kSsaWindowBytes)) {
    const size_t a = (s0 > kSsaWindowBase) ? s0 : kSsaWindowBase;
    const size_t b = (s1 < (kSsaWindowBase + kSsaWindowBytes)) ? s1 : (kSsaWindowBase + kSsaWindowBytes);
    memcpy(ssaWin + (a - kSsaWindowBase), dataPtr + (a - s0), b - a);
  }
}

bool prepareSdPartFile(bool isTech2Card, bool isEprom, uint64_t neededBytes,
                       File& outFile, const char*& outPartPath, const char*& outFinalPath,
                       char* errMsg, size_t errCap) {
  outPartPath  = isEprom ? "/tech2/eprom.bin.part" : "/tech2/tech2.bin.part";
  outFinalPath = isEprom ? "/tech2/eprom.bin"      : "/tech2/tech2.bin";
  if (!isTech2Card && !isEprom) return false;
  if (!boardHalEnsureSd() || SD_MMC.cardType() == CARD_NONE) return false;

  if (!SD_MMC.exists("/tech2") && !SD_MMC.mkdir("/tech2")) {
    snprintf(errMsg, errCap, "Failed to create /tech2 directory on MicroSD");
    return false;
  }
  if (SD_MMC.exists(outPartPath)) {
    (void)SD_MMC.remove(outPartPath);
  }

  const uint64_t need = (neededBytes > 0ULL) ? neededBytes : (isTech2Card ? 33554432ULL : 2097152ULL);
  const uint64_t totalB = SD_MMC.totalBytes();
  const uint64_t usedB  = SD_MMC.usedBytes();
  uint64_t freeB = (totalB > usedB) ? (totalB - usedB) : 0ULL;
  if (totalB > 0ULL && freeB < (need + 65536ULL) && SD_MMC.exists(outFinalPath)) {
    // Reclaim existing 32 MB target if card lacks room for two 32 MB copies simultaneously
    (void)SD_MMC.remove(outFinalPath);
    const uint64_t usedAfter = SD_MMC.usedBytes();
    freeB = (totalB > usedAfter) ? (totalB - usedAfter) : 0ULL;
  }
  if (totalB > 0ULL && freeB < need) {
    snprintf(errMsg, errCap, "SD full (%lu MB free, need %lu MB)",
             static_cast<unsigned long>(freeB / (1024ULL * 1024ULL)),
             static_cast<unsigned long>((need + 1048575ULL) / (1024ULL * 1024ULL)));
    return false;
  }

  outFile = SD_MMC.open(outPartPath, FILE_WRITE);
  if (!outFile) {
    snprintf(errMsg, errCap, "Cannot open %s for writing on MicroSD", outPartPath);
    return false;
  }
  return true;
}

bool flushStageBufferToSd(File& sdFile, uint8_t* stageBuf, size_t& stageUsed, char* errMsg, size_t errCap) {
  if (!sdFile || stageUsed == 0U) {
    stageUsed = 0U;
    return true;
  }
  const size_t want = stageUsed;
  const size_t wrote = sdFile.write(stageBuf, want);
  stageUsed = 0U;
  vTaskDelay(1); // Yield to lwIP TCP + esp-hosted SDIO + Task Watchdog
  if (wrote != want) {
    snprintf(errMsg, errCap, "SD write failed (SD full or card removed; wrote %u/%u B)",
             static_cast<unsigned>(wrote), static_cast<unsigned>(want));
    return false;
  }
  return true;
}

bool appendStagedSdBytes(File& sdFile, uint8_t* stageBuf, size_t stageCap, size_t& stageUsed,
                         const uint8_t* src, size_t len, char* errMsg, size_t errCap) {
  if (!sdFile || len == 0U) return true;
  size_t off = 0U;
  while (off < len) {
    const size_t space = stageCap - stageUsed;
    const size_t take  = ((len - off) < space) ? (len - off) : space;
    memcpy(stageBuf + stageUsed, src + off, take);
    stageUsed += take;
    off       += take;
    if (stageUsed == stageCap) {
      if (!flushStageBufferToSd(sdFile, stageBuf, stageUsed, errMsg, errCap)) {
        return false;
      }
    }
  }
  return true;
}

bool finalizeSdPartAtomic(File& sdFile, const char* partPath, const char* finalPath,
                          uint64_t expectedMinBytes, char* errMsg, size_t errCap) {
  if (!sdFile) return false;
  sdFile.flush();
  const size_t finalSz = sdFile.size();
  sdFile.close();
  vTaskDelay(1);

  if (expectedMinBytes > 0ULL && finalSz < expectedMinBytes) {
    (void)SD_MMC.remove(partPath);
    snprintf(errMsg, errCap, "Incomplete card image (%lu KB < %lu KB)",
             static_cast<unsigned long>(finalSz / 1024UL),
             static_cast<unsigned long>(expectedMinBytes / 1024ULL));
    return false;
  }
  if (SD_MMC.exists(finalPath)) {
    (void)SD_MMC.remove(finalPath);
  }
  if (!SD_MMC.rename(partPath, finalPath)) {
    snprintf(errMsg, errCap, "Atomic rename %s -> %s failed", partPath, finalPath);
    return false;
  }
  return true;
}

struct ChunkUploadSession {
  bool        active;
  char        fname[80];
  uint64_t    totalBytes;
  uint64_t    logicalOffset;
  uint64_t    lastChunkStart;
  uint64_t    lastChunkEnd;
  bool        isTech2Card;
  bool        isEprom;
  bool        sdAttempted;
  bool        writingSd;
  const char* partPath;
  const char* finalPath;
  File        sdPart;
  uint8_t*    stageBuf64k;
  size_t      stageCap;
  size_t      stageUsed;
  uint8_t*    rawChBuf;
  uint8_t*    ssaWin;
  uint8_t*    smallBuf;
  size_t      smallCap;
};

ChunkUploadSession s_chunkSess{};

void resetChunkSession(bool deletePartFile) {
  if (s_chunkSess.sdPart) {
    s_chunkSess.sdPart.close();
  }
  if (deletePartFile && s_chunkSess.partPath && boardHalSdMounted() && SD_MMC.exists(s_chunkSess.partPath)) {
    (void)SD_MMC.remove(s_chunkSess.partPath);
  }
  if (s_chunkSess.stageBuf64k) { heap_caps_free(s_chunkSess.stageBuf64k); s_chunkSess.stageBuf64k = nullptr; }
  if (s_chunkSess.rawChBuf)    { heap_caps_free(s_chunkSess.rawChBuf);    s_chunkSess.rawChBuf    = nullptr; }
  if (s_chunkSess.ssaWin)      { heap_caps_free(s_chunkSess.ssaWin);      s_chunkSess.ssaWin      = nullptr; }
  if (s_chunkSess.smallBuf)    { heap_caps_free(s_chunkSess.smallBuf);    s_chunkSess.smallBuf    = nullptr; }
  s_chunkSess.active         = false;
  s_chunkSess.fname[0]       = '\0';
  s_chunkSess.totalBytes     = 0ULL;
  s_chunkSess.logicalOffset  = 0ULL;
  s_chunkSess.lastChunkStart = 0ULL;
  s_chunkSess.lastChunkEnd   = 0ULL;
  s_chunkSess.isTech2Card    = false;
  s_chunkSess.isEprom        = false;
  s_chunkSess.sdAttempted    = false;
  s_chunkSess.writingSd      = false;
  s_chunkSess.partPath       = nullptr;
  s_chunkSess.finalPath      = nullptr;
  s_chunkSess.stageCap       = 0U;
  s_chunkSess.stageUsed      = 0U;
  s_chunkSess.smallCap       = 0U;
}

esp_err_t handleHttpGetRoot(httpd_req_t* req) {
  char ua[192] = "";
  (void)httpd_req_get_hdr_value_str(req, "User-Agent", ua, sizeof(ua));
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  if (isLegacyXpUserAgent(ua)) {
    return httpd_resp_send(req, kHtmlXpLegacy, HTTPD_RESP_USE_STRLEN);
  }
  return httpd_resp_send(req, kHtmlModern, HTTPD_RESP_USE_STRLEN);
}

// =============================================================================
// Modern 256 KB Chunked Upload Endpoint:
//   POST /api/setup_chunk?name=...&offset=...&total=...&final=0|1
// =============================================================================
esp_err_t handleHttpPostChunk(httpd_req_t* req) {
  if (!s_prov) return sendHttpTextError(req, "500 Internal Server Error", "Provisioning state not initialized");
  boostUploadSocketTimeouts(req, 75);

  char query[320] = "";
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
    return sendHttpTextError(req, "400 Bad Request", "Missing or truncated chunk query parameters");
  }

  char rawName[128] = "";
  char offStr[28]   = "0";
  char totStr[28]   = "0";
  char finStr[8]    = "0";
  (void)httpd_query_key_value(query, "name",   rawName, sizeof(rawName));
  (void)httpd_query_key_value(query, "offset", offStr,  sizeof(offStr));
  (void)httpd_query_key_value(query, "total",  totStr,  sizeof(totStr));
  (void)httpd_query_key_value(query, "final",  finStr,  sizeof(finStr));

  char fname[80] = "upload.bin";
  urlDecodeFileName(rawName, fname, sizeof(fname));
  const uint64_t chunkOff   = strtoull(offStr, nullptr, 10);
  const uint64_t totalBytes = strtoull(totStr, nullptr, 10);
  const bool     isFinal    = (finStr[0] == '1');
  const size_t   chunkLen   = req->content_len;

  strncpy(s_webActiveFile, fname, sizeof(s_webActiveFile) - 1U);
  s_webActiveFile[sizeof(s_webActiveFile) - 1U] = '\0';

  if (chunkOff == 0ULL) {
    resetChunkSession(true);
    s_webBytesRx = 0U;
    strncpy(s_chunkSess.fname, fname, sizeof(s_chunkSess.fname) - 1U);
    s_chunkSess.fname[sizeof(s_chunkSess.fname) - 1U] = '\0';
    s_chunkSess.totalBytes = totalBytes;
    classifySetupTarget(fname, totalBytes, s_chunkSess.isTech2Card, s_chunkSess.isEprom);

    if ((s_chunkSess.isTech2Card || s_chunkSess.isEprom) && boardHalEnsureSd() && SD_MMC.cardType() != CARD_NONE) {
      s_chunkSess.sdAttempted = true;
      char sdErr[96] = "";
      if (!prepareSdPartFile(s_chunkSess.isTech2Card, s_chunkSess.isEprom, totalBytes,
                             s_chunkSess.sdPart, s_chunkSess.partPath, s_chunkSess.finalPath,
                             sdErr, sizeof(sdErr))) {
        resetChunkSession(true);
        return sendHttpTextError(req, "507 Insufficient Storage", sdErr);
      }
      s_chunkSess.stageBuf64k = static_cast<uint8_t*>(
          heap_caps_malloc(kSdStageBufBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
      s_chunkSess.stageCap = kSdStageBufBytes;
      if (!s_chunkSess.stageBuf64k) {
        s_chunkSess.stageBuf64k = static_cast<uint8_t*>(heap_caps_malloc(16384U, MALLOC_CAP_8BIT));
        s_chunkSess.stageCap = 16384U;
      }
      if (!s_chunkSess.stageBuf64k) {
        resetChunkSession(true);
        return sendHttpTextError(req, "500 Internal Server Error", "Out of PSRAM for 64 KB SD write buffer");
      }
      s_chunkSess.writingSd = true;
    }

    if (s_chunkSess.isTech2Card) {
      s_chunkSess.rawChBuf = static_cast<uint8_t*>(heap_caps_calloc(1U, kChTableBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
      s_chunkSess.ssaWin   = static_cast<uint8_t*>(heap_caps_calloc(1U, kSsaWindowBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    } else if (totalBytes > 0ULL && totalBytes <= (6ULL * 1024ULL * 1024ULL)) {
      s_chunkSess.smallCap = static_cast<size_t>(totalBytes);
      s_chunkSess.smallBuf = static_cast<uint8_t*>(heap_caps_malloc(s_chunkSess.smallCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    s_chunkSess.active = true;
  } else if (!s_chunkSess.active || strcmp(s_chunkSess.fname, fname) != 0) {
    return sendHttpTextError(req, "409 Conflict", "Upload session expired or filename changed; restart upload");
  }

  // Idempotent Wi-Fi retry handling: if the previous chunk succeeded on ESP32 but the Wi-Fi ACK
  // dropped on the air, the browser retries the exact same offset. Drain body & acknowledge cleanly!
  bool isDuplicateRetry = false;
  if (chunkOff != s_chunkSess.logicalOffset) {
    if (chunkOff == s_chunkSess.lastChunkStart &&
        (chunkOff + chunkLen) == s_chunkSess.lastChunkEnd &&
        !isFinal) {
      isDuplicateRetry = true;
    } else if (chunkOff < s_chunkSess.logicalOffset && s_chunkSess.writingSd) {
      char flErr[96] = "";
      if (!flushStageBufferToSd(s_chunkSess.sdPart, s_chunkSess.stageBuf64k, s_chunkSess.stageUsed, flErr, sizeof(flErr)) ||
          !s_chunkSess.sdPart.seek(static_cast<size_t>(chunkOff))) {
        resetChunkSession(true);
        return sendHttpTextError(req, "500 Internal Server Error", flErr[0] ? flErr : "SD seek failed on retry");
      }
      s_chunkSess.logicalOffset = chunkOff;
    } else {
      char offErr[96];
      snprintf(offErr, sizeof(offErr), "Offset mismatch (expected %llu, got %llu)",
               static_cast<unsigned long long>(s_chunkSess.logicalOffset),
               static_cast<unsigned long long>(chunkOff));
      return sendHttpTextError(req, "409 Conflict", offErr);
    }
  }

  uint8_t* recvBuf = static_cast<uint8_t*>(heap_caps_malloc(kNetRecvBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!recvBuf) recvBuf = static_cast<uint8_t*>(heap_caps_malloc(kNetRecvBytes, MALLOC_CAP_8BIT));
  if (!recvBuf) {
    return sendHttpTextError(req, "500 Internal Server Error", "Out of RAM for TCP receive buffer");
  }

  size_t rem = chunkLen;
  size_t rxSinceYield = 0U;
  uint8_t timeoutRetries = 0U;
  while (rem > 0U) {
    const size_t ask = (rem > kNetRecvBytes) ? kNetRecvBytes : rem;
    const int got = httpd_req_recv(req, reinterpret_cast<char*>(recvBuf), ask);
    if (got <= 0) {
      if (got == HTTPD_SOCK_ERR_TIMEOUT && ++timeoutRetries < 6U) {
        vTaskDelay(1);
        continue;
      }
      heap_caps_free(recvBuf);
      return sendHttpTextError(req, "408 Request Timeout", "Socket receive interrupted during chunk");
    }
    timeoutRetries = 0U;
    const size_t n = static_cast<size_t>(got);
    rem -= n;

    if (!isDuplicateRetry) {
      s_webBytesRx = static_cast<uint32_t>(s_chunkSess.logicalOffset + n);
      if (s_chunkSess.writingSd) {
        const size_t maxKeep = (s_chunkSess.isTech2Card && (s_chunkSess.logicalOffset + n) > kTech2CardBytes)
                                   ? ((s_chunkSess.logicalOffset < kTech2CardBytes)
                                          ? static_cast<size_t>(kTech2CardBytes - s_chunkSess.logicalOffset)
                                          : 0U)
                                   : n;
        if (maxKeep > 0U) {
          char wrErr[96] = "";
          if (!appendStagedSdBytes(s_chunkSess.sdPart, s_chunkSess.stageBuf64k, s_chunkSess.stageCap,
                                   s_chunkSess.stageUsed, recvBuf, maxKeep, wrErr, sizeof(wrErr))) {
            heap_caps_free(recvBuf);
            resetChunkSession(true);
            return sendHttpTextError(req, "507 Insufficient Storage", wrErr);
          }
        }
      }
      if (s_chunkSess.smallBuf && (s_chunkSess.logicalOffset + n) <= s_chunkSess.smallCap) {
        memcpy(s_chunkSess.smallBuf + s_chunkSess.logicalOffset, recvBuf, n);
      }
      if (s_chunkSess.isTech2Card) {
        captureCardSecuritySlices(recvBuf, n, static_cast<size_t>(s_chunkSess.logicalOffset),
                                  s_chunkSess.rawChBuf, s_chunkSess.ssaWin);
      }
      s_chunkSess.logicalOffset += n;
    }

    rxSinceYield += n;
    if (rxSinceYield >= 32768U) {
      rxSinceYield = 0U;
      vTaskDelay(1);
    } else {
      yield();
    }
  }
  heap_caps_free(recvBuf);

  if (!isDuplicateRetry) {
    s_chunkSess.lastChunkStart = chunkOff;
    s_chunkSess.lastChunkEnd   = s_chunkSess.logicalOffset;
  }

  if (!isFinal) {
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, "CHUNK_OK", HTTPD_RESP_USE_STRLEN);
  }

  if (totalBytes > 0ULL && s_chunkSess.logicalOffset != totalBytes) {
    char szErr[96];
    snprintf(szErr, sizeof(szErr), "Size mismatch at end (%llu / %llu bytes)",
             static_cast<unsigned long long>(s_chunkSess.logicalOffset),
             static_cast<unsigned long long>(totalBytes));
    resetChunkSession(true);
    return sendHttpTextError(req, "400 Bad Request", szErr);
  }

  bool wroteSdOk = false;
  const bool wasEprom = s_chunkSess.isEprom;
  const bool wasCard  = s_chunkSess.isTech2Card;
  const uint64_t finalBytes = s_chunkSess.logicalOffset;

  if (s_chunkSess.writingSd) {
    char finErr[96] = "";
    if (!flushStageBufferToSd(s_chunkSess.sdPart, s_chunkSess.stageBuf64k, s_chunkSess.stageUsed, finErr, sizeof(finErr)) ||
        !finalizeSdPartAtomic(s_chunkSess.sdPart, s_chunkSess.partPath, s_chunkSess.finalPath,
                              wasCard ? 16777216ULL : 131072ULL, finErr, sizeof(finErr))) {
      resetChunkSession(true);
      return sendHttpTextError(req, "500 Internal Server Error", finErr);
    }
    wroteSdOk = true;
  }

  if (s_chunkSess.ssaWin) {
    inspectMemoryArtifact(s_chunkSess.ssaWin, kSsaWindowBytes, *s_prov);
  }
  if (s_chunkSess.smallBuf && finalBytes > 0ULL && finalBytes <= s_chunkSess.smallCap) {
    inspectMemoryArtifact(s_chunkSess.smallBuf, static_cast<size_t>(finalBytes), *s_prov);
  }

  resetChunkSession(false);

  s_prov->filesProcessed++;
  char nvsMsg[96] = "";
  const bool nvsOk = commitAccumulatedToSecNvs(*s_prov, nvsMsg, sizeof(nvsMsg));

  char reply[240];
  snprintf(reply, sizeof(reply),
           "[OK] %s (%lu KB)%s | %s",
           fname,
           static_cast<unsigned long>(finalBytes / 1024ULL),
           wroteSdOk ? (wasEprom ? " -> Saved /tech2/eprom.bin on SD" : " -> Saved /tech2/tech2.bin on SD")
                     : ((wasCard || wasEprom) ? " (No SD card inserted; extracted to sec_nvs only)" : ""),
           nvsOk ? nvsMsg : "Staged (upload dllsecurity.dll / .jar or card .bin to finalize sec_nvs)");
  strncpy(s_prov->lastSummary, reply, sizeof(s_prov->lastSummary) - 1U);
  s_prov->lastSummary[sizeof(s_prov->lastSummary) - 1U] = '\0';

  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  return httpd_resp_send(req, reply, HTTPD_RESP_USE_STRLEN);
}

// =============================================================================
// Legacy XP HTML4 multipart/form-data + Single-POST Streaming Endpoint:
//   POST /api/setup_upload  (also aliased at /upload)
// =============================================================================
esp_err_t handleHttpPostUpload(httpd_req_t* req) {
  if (!s_prov) return sendHttpTextError(req, "500 Internal Server Error", "Provisioning state not initialized");
  boostUploadSocketTimeouts(req, 180);

  char fname[80] = "upload.bin";
  char query[256] = "";
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
    char rawName[128] = "";
    if (httpd_query_key_value(query, "name", rawName, sizeof(rawName)) == ESP_OK) {
      urlDecodeFileName(rawName, fname, sizeof(fname));
    }
  }
  strncpy(s_webActiveFile, fname, sizeof(s_webActiveFile) - 1U);
  s_webActiveFile[sizeof(s_webActiveFile) - 1U] = '\0';
  s_webBytesRx = 0U;

  char ct[160] = "";
  (void)httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof(ct));
  const bool isMultipart = (strncasecmp(ct, "multipart/form-data", 19) == 0);

  const size_t totalContent = req->content_len;
  bool isTech2Card = false;
  bool isEprom     = false;
  classifySetupTarget(fname, totalContent, isTech2Card, isEprom);

  File sdOut;
  const char* partPath  = nullptr;
  const char* finalPath = nullptr;
  bool writingSd        = false;
  char sdErr[96]        = "";

  if (!isMultipart && (isTech2Card || isEprom) && boardHalEnsureSd() && SD_MMC.cardType() != CARD_NONE) {
    if (!prepareSdPartFile(isTech2Card, isEprom, totalContent, sdOut, partPath, finalPath, sdErr, sizeof(sdErr))) {
      return sendHttpTextError(req, "507 Insufficient Storage", sdErr);
    }
    writingSd = true;
  }

  uint8_t* chunk = static_cast<uint8_t*>(heap_caps_malloc(kNetRecvBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!chunk) chunk = static_cast<uint8_t*>(heap_caps_malloc(kNetRecvBytes, MALLOC_CAP_8BIT));
  uint8_t* stageBuf = static_cast<uint8_t*>(heap_caps_malloc(kSdStageBufBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  size_t   stageCap = kSdStageBufBytes;
  if (!stageBuf) {
    stageBuf = static_cast<uint8_t*>(heap_caps_malloc(16384U, MALLOC_CAP_8BIT));
    stageCap = 16384U;
  }
  size_t stageUsed = 0U;

  if (!chunk || !stageBuf) {
    if (sdOut) sdOut.close();
    if (chunk) heap_caps_free(chunk);
    if (stageBuf) heap_caps_free(stageBuf);
    return sendHttpTextError(req, "500 Internal Server Error", "Out of PSRAM for streaming upload buffers");
  }

  const size_t capSmall = (!isTech2Card && totalContent > 0U && totalContent <= (6UL * 1024UL * 1024UL))
                              ? totalContent : 0U;
  uint8_t* smallBuf = capSmall ? static_cast<uint8_t*>(heap_caps_malloc(capSmall, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))
                               : nullptr;

  uint8_t* rawChBuf = isTech2Card ? static_cast<uint8_t*>(heap_caps_calloc(1U, kChTableBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))
                                  : nullptr;
  uint8_t* ssaWin   = isTech2Card ? static_cast<uint8_t*>(heap_caps_calloc(1U, kSsaWindowBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))
                                  : nullptr;

  size_t rem = req->content_len;
  size_t payloadOffset = 0U;
  size_t rxSinceYield  = 0U;
  bool   multipartHdrSkipped = !isMultipart;
  uint8_t timeoutRetries = 0U;
  bool   streamAborted = false;
  char   abortReason[96] = "Connection interrupted before upload finished";

  while (rem > 0U) {
    const size_t ask = (rem > kNetRecvBytes) ? kNetRecvBytes : rem;
    const int got = httpd_req_recv(req, reinterpret_cast<char*>(chunk), ask);
    if (got <= 0) {
      if (got == HTTPD_SOCK_ERR_TIMEOUT && ++timeoutRetries < 10U) {
        vTaskDelay(1);
        continue;
      }
      streamAborted = true;
      break;
    }
    timeoutRetries = 0U;
    rem -= static_cast<size_t>(got);
    s_webBytesRx += static_cast<uint32_t>(got);

    const uint8_t* dataPtr = chunk;
    size_t dataLen = static_cast<size_t>(got);

    // Strip leading multipart/form-data headers on classic Windows XP IE6-8 form POST
    if (!multipartHdrSkipped) {
      for (size_t i = 0U; i + 3U < dataLen; ++i) {
        if (dataPtr[i] == '\r' && dataPtr[i + 1] == '\n' &&
            dataPtr[i + 2] == '\r' && dataPtr[i + 3] == '\n') {
          // Extract filename="..." from Content-Disposition (including filenames with spaces!)
          const char* hdrBeg = reinterpret_cast<const char*>(dataPtr);
          for (size_t k = 0U; k + 10U < i; ++k) {
            if (strncasecmp(hdrBeg + k, "filename=\"", 10) == 0) {
              char mpRaw[112] = "";
              size_t m = 0U;
              for (size_t p = k + 10U; p < i && hdrBeg[p] != '"' && m + 1U < sizeof(mpRaw); ++p) {
                mpRaw[m++] = hdrBeg[p];
              }
              mpRaw[m] = '\0';
              if (mpRaw[0]) {
                urlDecodeFileName(mpRaw, fname, sizeof(fname));
                strncpy(s_webActiveFile, fname, sizeof(s_webActiveFile) - 1U);
                s_webActiveFile[sizeof(s_webActiveFile) - 1U] = '\0';
              }
              break;
            }
          }
          classifySetupTarget(fname, totalContent, isTech2Card, isEprom);
          if (isTech2Card && !rawChBuf) {
            rawChBuf = static_cast<uint8_t*>(heap_caps_calloc(1U, kChTableBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            ssaWin   = static_cast<uint8_t*>(heap_caps_calloc(1U, kSsaWindowBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
          }
          if (!writingSd && (isTech2Card || isEprom) && boardHalEnsureSd() && SD_MMC.cardType() != CARD_NONE) {
            if (!prepareSdPartFile(isTech2Card, isEprom, isTech2Card ? 33554432ULL : 0ULL,
                                   sdOut, partPath, finalPath, abortReason, sizeof(abortReason))) {
              streamAborted = true;
              break;
            }
            writingSd = true;
          }
          dataPtr += (i + 4U);
          dataLen -= (i + 4U);
          multipartHdrSkipped = true;
          break;
        }
      }
      if (streamAborted) break;
      if (!multipartHdrSkipped) continue;
    }

    // Trim trailing multipart boundary ("\r\n------") on final chunk
    if (isMultipart && rem == 0U && dataLen > 8U) {
      for (size_t t = dataLen - 4U; t > 0U && (dataLen - t) < 160U; --t) {
        if (dataPtr[t] == '\r' && dataPtr[t + 1] == '\n' && dataPtr[t + 2] == '-' && dataPtr[t + 3] == '-') {
          dataLen = t;
          break;
        }
      }
    }

    if (writingSd && sdOut && dataLen > 0U) {
      const size_t maxKeep = (isTech2Card && (payloadOffset + dataLen) > kTech2CardBytes)
                                 ? ((payloadOffset < kTech2CardBytes) ? (kTech2CardBytes - payloadOffset) : 0U)
                                 : dataLen;
      if (maxKeep > 0U) {
        if (!appendStagedSdBytes(sdOut, stageBuf, stageCap, stageUsed, dataPtr, maxKeep,
                                 abortReason, sizeof(abortReason))) {
          streamAborted = true;
          break;
        }
      }
    }

    if (smallBuf && (payloadOffset + dataLen) <= capSmall) {
      memcpy(smallBuf + payloadOffset, dataPtr, dataLen);
    }

    if (isTech2Card && dataLen > 0U) {
      captureCardSecuritySlices(dataPtr, dataLen, payloadOffset, rawChBuf, ssaWin);
    }

    payloadOffset += dataLen;
    rxSinceYield  += dataLen;
    if (rxSinceYield >= 32768U) {
      rxSinceYield = 0U;
      vTaskDelay(1);
    } else {
      yield();
    }
  }

  bool wroteSdTech2 = false;
  if (!streamAborted && writingSd && sdOut) {
    if (!flushStageBufferToSd(sdOut, stageBuf, stageUsed, abortReason, sizeof(abortReason)) ||
        !finalizeSdPartAtomic(sdOut, partPath, finalPath, isTech2Card ? 16777216ULL : 131072ULL,
                              abortReason, sizeof(abortReason))) {
      streamAborted = true;
    } else {
      wroteSdTech2 = true;
    }
  } else if (sdOut) {
    sdOut.close();
    if (partPath && boardHalSdMounted() && SD_MMC.exists(partPath)) (void)SD_MMC.remove(partPath);
  }

  if (!streamAborted && ssaWin) {
    inspectMemoryArtifact(ssaWin, kSsaWindowBytes, *s_prov);
  }
  if (ssaWin)   heap_caps_free(ssaWin);
  if (rawChBuf) heap_caps_free(rawChBuf);
  if (!streamAborted && smallBuf && payloadOffset > 0U) {
    inspectMemoryArtifact(smallBuf, payloadOffset, *s_prov);
  }
  if (smallBuf) heap_caps_free(smallBuf);
  heap_caps_free(stageBuf);
  heap_caps_free(chunk);

  if (streamAborted) {
    return sendHttpTextError(req, "500 Internal Server Error", abortReason);
  }

  s_prov->filesProcessed++;
  char nvsMsg[96] = "";
  const bool nvsOk = commitAccumulatedToSecNvs(*s_prov, nvsMsg, sizeof(nvsMsg));

  char reply[240];
  snprintf(reply, sizeof(reply),
           "[OK] %s (%lu KB)%s | %s",
           fname,
           static_cast<unsigned long>(payloadOffset / 1024UL),
           wroteSdTech2 ? (isEprom ? " -> Saved /tech2/eprom.bin on SD" : " -> Saved /tech2/tech2.bin on SD") : "",
           nvsOk ? nvsMsg : "Staged (upload dllsecurity.dll / .jar or card .bin to finalize sec_nvs)");
  strncpy(s_prov->lastSummary, reply, sizeof(s_prov->lastSummary) - 1U);
  s_prov->lastSummary[sizeof(s_prov->lastSummary) - 1U] = '\0';

  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  return httpd_resp_send(req, reply, HTTPD_RESP_USE_STRLEN);
}

bool readTouchTapRelease(int16_t& outX, int16_t& outY) {
  static bool wasDown = false;
  static int16_t lx = 0, ly = 0;
  int16_t x = 0, y = 0;
  if (boardHalReadTouch(x, y)) {
    wasDown = true;
    lx = x;
    ly = y;
    return false;
  }
  if (wasDown) {
    wasDown = false;
    outX = lx;
    outY = ly;
    return true;
  }
  return false;
}

LGFX_Sprite* s_setupCanvas = nullptr;

void initStandaloneDisplay() {
  sa::initHardware(true);
  if (!s_setupCanvas) {
    s_setupCanvas = new LGFX_Sprite(&sa::tft());
    s_setupCanvas->setPsram(true);
    s_setupCanvas->setColorDepth(16);
    s_setupCanvas->createSprite(480, 320);
  }
}

void drawStandaloneCard(const char* hdr, const char* line1, const char* line2,
                        const char* line3, const char* line4,
                        const char* btnLeft, const char* btnRight, uint32_t accentRgb) {
  if (!s_setupCanvas) return;
  LGFX_Sprite& spr = *s_setupCanvas;

  auto rgb565 = [](uint32_t rgb) -> uint16_t {
    const uint8_t r = (rgb >> 16) & 0xFFU;
    const uint8_t g = (rgb >> 8) & 0xFFU;
    const uint8_t b = rgb & 0xFFU;
    return static_cast<uint16_t>(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
  };

  spr.fillScreen(rgb565(0x0D1217UL));
  spr.fillRoundRect(10, 12, 460, 44, 6, rgb565(0x13261DUL));
  spr.drawRoundRect(10, 12, 460, 44, 6, rgb565(accentRgb));
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(rgb565(0xF0F6FAUL));
  spr.drawString(hdr, 240, 34, &fonts::Font4);

  spr.fillRoundRect(10, 66, 460, 184, 6, rgb565(0x151D24UL));
  spr.drawRoundRect(10, 66, 460, 184, 6, rgb565(0x2A3846UL));
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(rgb565(accentRgb));
  if (line1) spr.drawString(line1, 22, 80, &fonts::Font2);
  spr.setTextColor(rgb565(0xDCE6EEUL));
  if (line2) spr.drawString(line2, 22, 114, &fonts::Font2);
  if (line3) spr.drawString(line3, 22, 146, &fonts::Font2);
  spr.setTextColor(rgb565(0x9CB2C4UL));
  if (line4) spr.drawString(line4, 22, 182, &fonts::Font2);

  if (btnLeft) {
    const int w = btnRight ? 222 : 460;
    spr.fillRoundRect(10, 262, w, 46, 7, rgb565(0x1D2832UL));
    spr.drawRoundRect(10, 262, w, 46, 7, rgb565(0x465A6CUL));
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(rgb565(0xF0F6FAUL));
    spr.drawString(btnLeft, 10 + w / 2, 285, &fonts::Font2);
  }
  if (btnRight) {
    spr.fillRoundRect(248, 262, 222, 46, 7, rgb565(0x136E3EUL));
    spr.drawRoundRect(248, 262, 222, 46, 7, rgb565(0x36D880UL));
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(rgb565(0xFFFFFFUL));
    spr.drawString(btnRight, 359, 285, &fonts::Font2);
  }
  spr.pushSprite(0, 0);
  boardHalSetBacklight255(210U);
}

// =============================================================================
// 4. Mode 1 (USB Thumb Drive Setup): 4 MB PSRAM FAT16 (No-SD) OR Full SD_MMC
// =============================================================================
static constexpr uint32_t kRam4MbSecs    = 8192U; // 4 MB = 8,192 x 512B sectors
static constexpr uint32_t kRam4MbFatSecs = 32U;
static constexpr uint32_t kRamRootEnts   = 128U;
static constexpr uint32_t kRamRootSecs   = (kRamRootEnts * 32U) / 512U;
uint8_t* s_usbRam4Mb = nullptr;
uint32_t s_usbDataLba0 = 0U;

void putU16Le(uint8_t* p, uint16_t v) { p[0] = v & 0xFFU; p[1] = (v >> 8) & 0xFFU; }
void putU32Le(uint8_t* p, uint32_t v) {
  p[0] = v & 0xFFU; p[1] = (v >> 8) & 0xFFU; p[2] = (v >> 16) & 0xFFU; p[3] = (v >> 24) & 0xFFU;
}
uint16_t getU16Le(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t getU32Le(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void setFatEntry4Mb(uint16_t clus, uint16_t val) {
  putU16Le(s_usbRam4Mb + 512U + clus * 2U, val);
  putU16Le(s_usbRam4Mb + (1U + kRam4MbFatSecs) * 512U + clus * 2U, val);
}
uint16_t getFatEntry4Mb(uint16_t clus) {
  return getU16Le(s_usbRam4Mb + 512U + clus * 2U);
}

uint16_t writeRam4MbFile(uint16_t& nextClus, const uint8_t* src, uint32_t len) {
  const uint32_t nClus = (len == 0U) ? 1U : ((len + 511U) / 512U);
  const uint16_t first = nextClus;
  for (uint32_t i = 0U; i < nClus; ++i) {
    const uint16_t c = static_cast<uint16_t>(first + i);
    setFatEntry4Mb(c, (i + 1U < nClus) ? static_cast<uint16_t>(c + 1U) : 0xFFFFU);
    uint8_t* dst = s_usbRam4Mb + (s_usbDataLba0 + (c - 2U)) * 512U;
    memset(dst, 0, 512U);
    if (src && (i * 512U) < len) {
      const uint32_t rem = len - i * 512U;
      memcpy(dst, src + i * 512U, (rem < 512U) ? rem : 512U);
    }
  }
  nextClus = static_cast<uint16_t>(first + nClus);
  return first;
}

bool build4MbPsramFat16() {
  s_usbRam4Mb = static_cast<uint8_t*>(heap_caps_calloc(kRam4MbSecs, 512U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!s_usbRam4Mb) return false;
  s_usbDataLba0 = 1U + (2U * kRam4MbFatSecs) + kRamRootSecs;

  uint8_t* bs = s_usbRam4Mb;
  bs[0] = 0xEB; bs[1] = 0x3C; bs[2] = 0x90;
  memcpy(bs + 3, "MSDOS5.0", 8U);
  putU16Le(bs + 11, 512U);
  bs[13] = 1U;
  putU16Le(bs + 14, 1U);
  bs[16] = 2U;
  putU16Le(bs + 17, static_cast<uint16_t>(kRamRootEnts));
  putU16Le(bs + 19, static_cast<uint16_t>(kRam4MbSecs));
  bs[21] = 0xF8U;
  putU16Le(bs + 22, static_cast<uint16_t>(kRam4MbFatSecs));
  putU16Le(bs + 24, 63U);
  putU16Le(bs + 26, 255U);
  bs[36] = 0x80U; bs[38] = 0x29U;
  putU32Le(bs + 39, secVaultDeviceSalt());
  memcpy(bs + 43, "GUNK_SETUP ", 11U);
  memcpy(bs + 54, "FAT16   ", 8U);
  bs[510] = 0x55U; bs[511] = 0xAAU;

  setFatEntry4Mb(0U, 0xFFF8U);
  setFatEntry4Mb(1U, 0xFFFFU);

  uint8_t* dir = s_usbRam4Mb + (1U + 2U * kRam4MbFatSecs) * 512U;
  memcpy(dir, "GUNK_SETUP ", 11U); dir[11] = 0x08U; dir += 32U;

  uint16_t nextClus = 2U;
  const uint32_t batLen = static_cast<uint32_t>(strlen(kXpToWin11ExtractBat));
  const uint16_t batClus = writeRam4MbFile(nextClus, reinterpret_cast<const uint8_t*>(kXpToWin11ExtractBat), batLen);
  memcpy(dir, "EXTRACT BAT", 11U); dir[11] = 0x20U; putU16Le(dir + 26, batClus); putU32Le(dir + 28, batLen); dir += 32U;

  const uint32_t rdmLen = static_cast<uint32_t>(strlen(kSetupReadmeTxt));
  const uint16_t rdmClus = writeRam4MbFile(nextClus, reinterpret_cast<const uint8_t*>(kSetupReadmeTxt), rdmLen);
  memcpy(dir, "README  TXT", 11U); dir[11] = 0x20U; putU16Le(dir + 26, rdmClus); putU32Le(dir + 28, rdmLen);
  return true;
}

bool harvest4MbPsramToSecNvs(bool requireReadyTxt, char* outMsg, size_t outCap) {
  if (!s_usbRam4Mb) return false;
  const uint8_t* root = s_usbRam4Mb + (1U + 2U * kRam4MbFatSecs) * 512U;
  bool readySeen = false;

  StreamProvisionState* st = static_cast<StreamProvisionState*>(
      heap_caps_calloc(1U, sizeof(StreamProvisionState), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!st) return false;

  for (uint32_t i = 0U; i < kRamRootEnts; ++i) {
    const uint8_t* e = root + i * 32U;
    if (e[0] == 0x00U) break;
    if (e[0] == 0xE5U || e[11] == 0x0FU || (e[11] & 0x18U) != 0U) continue;
    if (memcmp(e, "READY   TXT", 11U) == 0) { readySeen = true; continue; }
    if (memcmp(e, "EXTRACT BAT", 11U) == 0 || memcmp(e, "README  TXT", 11U) == 0) continue;

    const uint16_t clus0 = getU16Le(e + 26);
    const uint32_t fsz   = getU32Le(e + 28);
    if (clus0 < 2U || fsz == 0U || fsz > (3800UL * 1024UL)) continue;

    uint8_t* fbuf = static_cast<uint8_t*>(heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!fbuf) continue;
    uint16_t c = clus0;
    uint32_t copied = 0U;
    while (c >= 2U && c < 8190U && copied < fsz) {
      const uint32_t take = ((fsz - copied) > 512U) ? 512U : (fsz - copied);
      memcpy(fbuf + copied, s_usbRam4Mb + (s_usbDataLba0 + (c - 2U)) * 512U, take);
      copied += take;
      c = getFatEntry4Mb(c);
    }
    if (memcmp(e, "SL68K   BIN", 11U) == 0 && copied == SEC_TECH2_68K_LEN) {
      memcpy(st->solver68k, fbuf, SEC_TECH2_68K_LEN);
      st->have68k = true;
    } else if (memcmp(e, "SLCHAN  BIN", 11U) == 0 && copied == (SEC_TECH2_CH_COUNT * SEC_TECH2_CH_STRIDE)) {
      decodeRawChannelTable(fbuf, *st);
    } else {
      inspectMemoryArtifact(fbuf, copied, *st);
    }
    heap_caps_free(fbuf);
  }

  if (requireReadyTxt && !readySeen && !st->directVaultSaved) {
    heap_caps_free(st);
    return false;
  }
  const bool ok = commitAccumulatedToSecNvs(*st, outMsg, outCap);
  heap_caps_free(st);
  return ok;
}

#if GD_SETUP_MSC_OK
std::atomic<uint32_t> s_lastUsbWriteMs{0};

int32_t setupRamOnRead(uint32_t lba, uint32_t offset, void* buffer, uint32_t bufsize) {
  if (!s_usbRam4Mb || !buffer) return -1;
  const uint64_t off = static_cast<uint64_t>(lba) * 512ULL + offset;
  if (off + bufsize > static_cast<uint64_t>(kRam4MbSecs) * 512ULL) return -1;
  memcpy(buffer, s_usbRam4Mb + off, bufsize);
  return static_cast<int32_t>(bufsize);
}

int32_t setupRamOnWrite(uint32_t lba, uint32_t offset, uint8_t* buffer, uint32_t bufsize) {
  if (!s_usbRam4Mb || !buffer) return -1;
  const uint64_t off = static_cast<uint64_t>(lba) * 512ULL + offset;
  if (off + bufsize > static_cast<uint64_t>(kRam4MbSecs) * 512ULL) return -1;
  memcpy(s_usbRam4Mb + off, buffer, bufsize);
  s_lastUsbWriteMs.store(millis(), std::memory_order_release);
  return static_cast<int32_t>(bufsize);
}

bool setupRamOnStartStop(uint8_t power_condition, bool start, bool load_eject) {
  (void)power_condition; (void)start; (void)load_eject;
  return true;
}
#endif

} // namespace

void setupEmuQueryStatus(SetupEmuStatusInfo& out) {
  memset(&out, 0, sizeof(out));
  SecNvsDiagInfo diag{};
  secVaultQueryNvsDiag(diag);
  out.secNvsReady       = diag.nvsConfigured;
  out.hasExtTables      = diag.hasExtTables;
  out.channelCount      = diag.channelCount;
  out.secNvsBytes       = diag.storedBytes;
  out.spiffsBackupReady = backupStoreEnsureSpiffs();

  if (boardHalEnsureSd()) {
    out.sdMounted   = true;
    out.hasEpromBin = SD_MMC.exists("/tech2/eprom.bin") || SD_MMC.exists("/tech2/EPROM.BIN");
    if (SD_MMC.exists("/tech2/tech2.bin")) {
      File f = SD_MMC.open("/tech2/tech2.bin", FILE_READ);
      if (f) {
        out.hasTech2Bin = (f.size() >= (8UL * 1024UL * 1024UL));
        out.tech2SizeMb = static_cast<uint32_t>((f.size() + 524288UL) / (1024UL * 1024UL));
        f.close();
      }
    }
  }
}

void setupEmuUsbStandaloneRun() {
  // Check if MicroSD is inserted: if YES, pre-seed EXTRACT.BAT + README.TXT on SD root
  // and delegate to full MicroSD USBMSC mode (which supports 32 MB tech2.bin streaming!),
  // OR if NO MicroSD is inserted, mount our 4 MB PSRAM GUNK_SETUP FAT16 drive!
  if (boardHalEnsureSd() && SD_MMC.cardType() != CARD_NONE) {
    {
      File bf = SD_MMC.open("/EXTRACT.BAT", FILE_WRITE);
      if (bf) {
        bf.write(reinterpret_cast<const uint8_t*>(kXpToWin11ExtractBat), strlen(kXpToWin11ExtractBat));
        bf.flush();
        bf.close();
      }
      File rf = SD_MMC.open("/README_SETUP.TXT", FILE_WRITE);
      if (rf) {
        rf.write(reinterpret_cast<const uint8_t*>(kSetupReadmeTxt), strlen(kSetupReadmeTxt));
        rf.flush();
        rf.close();
      }
    }
    // Run full MicroSD USB MSC host (returns via reboot on Eject/Exit; boot hook imports staged files!)
    sdCardUsbMscStandaloneRun();
    return;
  }

  initStandaloneDisplay();

#if !GD_SETUP_MSC_OK
  drawStandaloneCard("USB THUMB DRIVE SETUP", "TinyUSB MSC unavailable in build config.",
                     "Use Mode 2 (Wi-Fi Web Setup @ 192.168.4.1) instead.", nullptr, nullptr,
                     "EXIT", nullptr, 0xE89B1CUL);
  for (;;) {
    int16_t tx = 0, ty = 0;
    if (readTouchTapRelease(tx, ty)) sa::exitToIcm67();
    delay(25);
  }
#else
  if (!build4MbPsramFat16()) {
    drawStandaloneCard("USB THUMB DRIVE SETUP", "PSRAM 4 MB allocation failed.",
                       nullptr, nullptr, nullptr, "EXIT", nullptr, 0xD62E3AUL);
    delay(2000);
    sa::exitToIcm67();
  }

  static USBMSC s_msc;
  s_msc.vendorID("GunkDiag");
  s_msc.productID("GUNK_SETUP");
  s_msc.productRevision("2.0");
  s_msc.mediaPresent(true);
  s_msc.onRead(setupRamOnRead);
  s_msc.onWrite(setupRamOnWrite);
  s_msc.onStartStop(setupRamOnStartStop);
  s_msc.begin(kRam4MbSecs, 512U);
  USB.begin();

  drawStandaloneCard("USB SETUP (4MB ZERO-SD RAM DISK)",
                     "GUNK_SETUP mounted over upper USB-OTG port!",
                     "1. Run EXTRACT.BAT on Windows XP / Win7 / Win10 / Win11",
                     "2. Or drag dllsecurity.dll / sec_vault.bin onto GUNK_SETUP",
                     "Zero PowerShell/.NET required (pure WSH JScript).",
                     "< EXIT", "BUILD NVS NOW", 0x20C872UL);

  char msg[96] = "";
  for (;;) {
    const uint32_t lw = s_lastUsbWriteMs.load(std::memory_order_acquire);
    if (lw != 0U && (millis() - lw) >= 1200UL) {
      s_lastUsbWriteMs.store(0U, std::memory_order_release);
      if (harvest4MbPsramToSecNvs(true, msg, sizeof(msg))) {
        s_msc.mediaPresent(false);
        s_msc.end();
        drawStandaloneCard("INTERNAL SEC_NVS CONFIGURED!",
                           "Hardware-salted SCV1 saved to sec_nvs (0xFE0000).",
                           msg, "Zero-MicroSD Security Access is now READY!",
                           "Rebooting cleanly...", nullptr, nullptr, 0x20C872UL);
        delay(1600);
        sa::exitToIcm67();
      }
    }

    int16_t tx = 0, ty = 0;
    if (readTouchTapRelease(tx, ty) && ty >= 255) {
      if (tx < 240) {
        s_msc.mediaPresent(false);
        s_msc.end();
        sa::exitToIcm67();
      } else {
        if (harvest4MbPsramToSecNvs(false, msg, sizeof(msg))) {
          s_msc.mediaPresent(false);
          s_msc.end();
          drawStandaloneCard("INTERNAL SEC_NVS CONFIGURED!",
                             "Hardware-salted SCV1 saved to sec_nvs (0xFE0000).",
                             msg, "Zero-MicroSD Security Access is now READY!",
                             "Rebooting cleanly...", nullptr, nullptr, 0x20C872UL);
          delay(1600);
          sa::exitToIcm67();
        } else {
          drawStandaloneCard("USB SETUP (4MB ZERO-SD RAM DISK)",
                             "No valid $27 / vault files found yet:",
                             msg,
                             "Run EXTRACT.BAT on PC or drag dllsecurity.dll first.",
                             nullptr, "< EXIT", "BUILD NVS NOW", 0xE89B1CUL);
        }
      }
    }
    delay(25);
  }
#endif
}

void setupEmuWifiStandaloneRun() {
  initStandaloneDisplay();
  (void)boardHalEnsureSd();

  drawStandaloneCard("WI-FI WEB SETUP (XP -> WIN11)",
                     "Waking onboard ESP32-C6 Wi-Fi 6 radio...",
                     "Starting Dual HTTP (Port 80) + HTTPS (Port 443)...",
                     nullptr, nullptr, nullptr, nullptr, 0x2490E8UL);

#if defined(CONFIG_IDF_TARGET_ESP32P4)
  gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), GPIO_MODE_OUTPUT);
  gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), 0);
  delay(35);
  gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), 1);
  delay(950);
#endif

  s_prov = static_cast<StreamProvisionState*>(
      heap_caps_calloc(1U, sizeof(StreamProvisionState), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  WiFi.softAP("GunkDiag-Setup");

  // 1. Start HTTP Server on Port 80 (Windows XP / IE6-8 + universal zero-cert-warning access)
  httpd_handle_t httpSrv = nullptr;
  httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
  hcfg.server_port       = 80;
  hcfg.ctrl_port         = 32768;
  hcfg.stack_size        = 12288;
  hcfg.max_uri_handlers  = 8;
  hcfg.recv_wait_timeout = 120;
  hcfg.send_wait_timeout = 120;
  hcfg.lru_purge_enable  = true;

  const httpd_uri_t uriGet        = { "/",                 HTTP_GET,  handleHttpGetRoot,    nullptr };
  const httpd_uri_t uriPostChunk  = { "/api/setup_chunk",  HTTP_POST, handleHttpPostChunk,  nullptr };
  const httpd_uri_t uriPostApiUp  = { "/api/setup_upload", HTTP_POST, handleHttpPostUpload, nullptr };
  const httpd_uri_t uriPostLegacy = { "/upload",           HTTP_POST, handleHttpPostUpload, nullptr };

  if (httpd_start(&httpSrv, &hcfg) == ESP_OK) {
    httpd_register_uri_handler(httpSrv, &uriGet);
    httpd_register_uri_handler(httpSrv, &uriPostChunk);
    httpd_register_uri_handler(httpSrv, &uriPostApiUp);
    httpd_register_uri_handler(httpSrv, &uriPostLegacy);
  }

  // 2. Start HTTPS Server on Port 443 simultaneously alongside HTTP Port 80
  httpd_handle_t httpsSrv = nullptr;
#if defined(CONFIG_ESP_HTTPS_SERVER_ENABLE)
  httpd_ssl_config_t scfg = HTTPD_SSL_CONFIG_DEFAULT();
  scfg.httpd.server_port       = 443;
  scfg.httpd.ctrl_port         = 32769;
  scfg.httpd.stack_size        = 12288;
  scfg.httpd.max_uri_handlers  = 8;
  scfg.httpd.recv_wait_timeout = 120;
  scfg.httpd.send_wait_timeout = 120;
  scfg.httpd.lru_purge_enable  = true;
  scfg.servercert              = reinterpret_cast<const uint8_t*>(kSelfSignedCertPem);
  scfg.servercert_len          = sizeof(kSelfSignedCertPem);
  scfg.prvtkey_pem             = reinterpret_cast<const uint8_t*>(kSelfSignedKeyPem);
  scfg.prvtkey_len             = sizeof(kSelfSignedKeyPem);
  if (httpd_ssl_start(&httpsSrv, &scfg) == ESP_OK) {
    httpd_register_uri_handler(httpsSrv, &uriGet);
    httpd_register_uri_handler(httpsSrv, &uriPostChunk);
    httpd_register_uri_handler(httpsSrv, &uriPostApiUp);
    httpd_register_uri_handler(httpsSrv, &uriPostLegacy);
  }
#endif

  uint32_t lastUiMs = 0U;
  for (;;) {
    const uint32_t now = millis();
    if ((now - lastUiMs) >= 450UL) {
      lastUiMs = now;
      char l2[64], l3[72], l4[72];
      snprintf(l2, sizeof(l2), "Wi-Fi AP: GunkDiag-Setup   |   http://192.168.4.1");
      snprintf(l3, sizeof(l3), "Active: %.36s (%lu KB RX)",
               s_webActiveFile, static_cast<unsigned long>(s_webBytesRx / 1024UL));
      snprintf(l4, sizeof(l4), "%s",
               (s_prov && s_prov->lastSummary[0])
                   ? s_prov->lastSummary
                   : (boardHalSdMounted() ? "SD Mounted: 32MB tech2.bin streams to /tech2/ + sec_nvs"
                                          : "Zero-SD Mode: Extracts $27 + channels straight to sec_nvs"));
      drawStandaloneCard("WI-FI WEB SETUP (HTTP :80 / HTTPS :443)",
                         "Auto-Serves XP HTML4/ES3 or Modern Drag & Drop UI",
                         l2, l3, l4,
                         "POWER OFF WI-FI & EXIT", nullptr, 0x20C872UL);
    }

    int16_t tx = 0, ty = 0;
    if (readTouchTapRelease(tx, ty) && ty >= 255) {
      break;
    }
    delay(25);
  }

  if (httpsSrv) httpd_ssl_stop(httpsSrv);
  if (httpSrv)  httpd_stop(httpSrv);
  resetChunkSession(true);
  WiFi.softAPdisconnect(true);
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
  (void)esp_wifi_stop();
  (void)esp_wifi_deinit();
  delay(60);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
  gpio_set_direction(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), GPIO_MODE_OUTPUT);
  gpio_set_level(static_cast<gpio_num_t>(ws_p4_35::kPinC6Reset), 0);
#endif
  heap_caps_free(s_prov);
  s_prov = nullptr;
  sa::exitToIcm67();
}
