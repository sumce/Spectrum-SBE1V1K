'use strict';
'require view';
'require fs';
'require poll';

/* SPDX-License-Identifier: GPL-2.0-only */
function readStatus() {
    return fs.exec('/usr/sbin/sbe-status', []).then(function(result) {
        if (result.code !== 0 || !result.stdout)
            throw new Error('读取设备状态失败');
        return result.stdout.trim().split('\n');
    });
}
function textNode(s) {
    return document.createTextNode(String(s));
}
function table(headers, rows) {
    return E('div', { 'style':'overflow-x:auto' }, [
        E('table', { 'class':'table' }, [
            E('tr', { 'class':'tr table-titles' }, headers.map(function(h) {
                return E('th', { 'class':'th' }, [textNode(h)]);
            }))
        ].concat(rows.map(function(row) {
            return E('tr', { 'class':'tr' }, row.map(function(v) {
                return E('td', { 'class':'td', 'style':'white-space:nowrap' }, [textNode(v)]);
            }));
        })))
    ]);
}
function hardware(lines) {
    var ports = [], services = [], extras = [];
    lines.forEach(function(line) {
        var m = line.match(/^(lan[123]|wan)\s+(\S+)\s+link=(\S+)\s+Mbps=(\S+)\s+br-lan=(\S+) RX\/TX-pkts=(\S+) errors=(\S+)/);
        if (m) {
            ports.push([m[1].toUpperCase(), m[2], m[3] === 'up' ? '已连接' : m[3] === 'down' ? '未连接' : m[3],
                m[4], m[5] === 'yes' ? '是' : '否', m[6], m[7]]);
        } else if (/^(lan[123]|wan)\s/.test(line)) {
            var f = line.trim().split(/\s+/);
            ports.push([f[0].toUpperCase(),f[1],'未注册','—','—','—','—']);
        } else if (/^(DHCPv4 |SSH |LuCI )/.test(line)) {
            services.push([line.split(' ')[0], line.slice(line.indexOf(' ')+1).replace(/=yes/g,'=是').replace(/=no\b/g,'=否')]);
        } else if (!/^Listeners /.test(line)) {
            extras.push(line);
        }
    });
    return [
        E('h3',{},'以太网端口'),
        table(['端口','规格','链路','协商速率 (Mbps)','加入 LAN','收 / 发包','收 / 发错误'], ports),
        E('h3',{},'管理服务'),
        table(['服务','进程与监听端口'],services),
        E('h3',{},'硬件与加速计数'),
        E('pre',{'style':'white-space:pre-wrap;overflow-wrap:anywhere'},[textNode(extras.join('\n'))])
    ];
}
return view.extend({
    load: function() { return readStatus(); },
    render: function(lines) {
        var inner = E('div', {}, hardware(lines));
        var updated = E('small');
        function mark(ok) {
            updated.textContent = ok ? '上次更新 ' + new Date().toLocaleTimeString() : '刷新失败，保留上一次结果';
        }
        mark(true);
        poll.add(function() {
            return readStatus().then(function(next) {
                inner.replaceChildren.apply(inner, hardware(next));
                mark(true);
            }).catch(function() { mark(false); });
        }, 5);
        return E('div',{},[
            E('h2',{},'Spectrum SBE1V1K · R3'),
            E('p',{},'内存测试模式，重启会丢失设置。每 5 秒刷新一次。'),
            updated,
            inner,
            E('p',{},'让无线终端经 WAN 持续下载，观察 PPE 的 packets_sum 和两端 DS 的收发计数。with_packets 表示有过流量的流表项数。流量结束后，表项过期会让合计值下降。')
        ]);
    },
    handleSave: null,
    handleSaveApply: null,
    handleReset: null
});
