/* rtunnel 文件管理器纯逻辑内核（无 DOM、无网络）
 *
 * 从 fs-ui.js 拆出的可单测函数：虚拟路径、目录排序、展开路径顺序、选中集合同步。
 * 只给 fs-ui.js 与单测脚本使用，不直接操作界面；渲染、事件与协议仍在 fs-ui.js。
 *
 *   var core = RtunnelFsCore;
 *   core.join('/', 'a') // '/a'
 *   core.sortEntries(list, { key: 'size', dir: -1 }, '/dir', sizeOf)
 */
(function (global) {
    'use strict';

    function join(dir, name) {
        return (dir === '/' ? '' : dir) + '/' + name;
    }

    function parentOf(p) {
        var i = p.lastIndexOf('/');
        return i <= 0 ? '/' : p.slice(0, i);
    }

    function baseName(p) {
        var i = p.lastIndexOf('/');
        return i < 0 ? p : p.slice(i + 1);
    }

    function compareName(a, b) {
        return String(a == null ? '' : a).localeCompare(String(b == null ? '' : b), 'zh-CN');
    }

    // 刷新已展开目录时父目录先于子目录，避免子目录请求早于父目录
    function sortExpandedPaths(paths) {
        return paths.slice().sort(function (a, b) {
            var da = a.split('/').length, db = b.split('/').length;
            return da - db || String(a).localeCompare(String(b));
        });
    }

    // 目录永远在文件前面；按大小排序时未统计（null）的目录排最后，同值用名称兜底
    function sortEntries(list, state, parent, sizeOf) {
        var key = state.key || 'name';
        var dir = state.dir || 1;
        list.sort(function (a, b) {
            if (key === 'size') {
                var ax = sizeOf ? sizeOf(a, join(parent, a.name)) : a.size;
                var bx = sizeOf ? sizeOf(b, join(parent, b.name)) : b.size;
                if (ax === null && bx === null) return compareName(a.name, b.name);
                if (ax === null) return 1;
                if (bx === null) return -1;
                if (ax !== bx) return dir * (ax - bx);
                return compareName(a.name, b.name);
            }
            var d = (a.type === 'dir' ? 0 : 1) - (b.type === 'dir' ? 0 : 1);
            if (d) return d;
            var x = a[key], y = b[key];
            if (key === 'name') return dir * compareName(x, y);
            return dir * ((Number(x) || 0) - (Number(y) || 0));
        });
        return list;
    }

    // 选中集合的顶层路径：祖先已选中时忽略后代，避免删除/移动重复处理
    function selectedRoots(sel, cwd) {
        var out = [];
        sel.forEach(function (p) {
            var a = parentOf(p);
            while (a && a.length >= cwd.length) {
                if (sel.has(a)) return;
                if (a === cwd) break;
                a = parentOf(a);
            }
            out.push(p);
        });
        return out;
    }

    // 祖先目录里自身没选中、但有选中后代的目录（界面显示 indeterminate）
    function partialDirs(sel, cwd) {
        var out = new Set();
        sel.forEach(function (p) {
            var a = parentOf(p);
            while (a && a.length > cwd.length) {
                if (!sel.has(a)) out.add(a);
                a = parentOf(a);
            }
        });
        return out;
    }

    // 可见行顺序上的范围选中边界；锚点或目标不在当前列表里返回 null
    function rangeBounds(items, anchor, target) {
        var a = items.indexOf(anchor), b = items.indexOf(target);
        if (a < 0 || b < 0) return null;
        if (a > b) { var t = a; a = b; b = t; }
        return { a: a, b: b };
    }

    global.RtunnelFsCore = {
        join: join,
        parentOf: parentOf,
        baseName: baseName,
        compareName: compareName,
        sortExpandedPaths: sortExpandedPaths,
        sortEntries: sortEntries,
        selectedRoots: selectedRoots,
        partialDirs: partialDirs,
        rangeBounds: rangeBounds
    };
})(typeof window !== 'undefined' ? window : globalThis);
