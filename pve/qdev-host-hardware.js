/*
 * qdev-host Hardware panel integration
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Browser-only overlay for the Proxmox VE 9 web UI: qdev-host devices appear
 * as rows of a VM's Hardware panel and can be added (Add > qdev-host Device)
 * and removed there.  The rows do not live in the VM config; they come from
 * the node's qdev-host service (qdev-host-api.service), which is called with
 * this session's PVE ticket in an Authorization header and authorises it
 * through the node's own /access/ticket.  Nothing here changes pveproxy.
 */
(function () {
    if (typeof Ext === 'undefined' || typeof PVE === 'undefined' || typeof Proxmox === 'undefined') { return; }
    const ENDPOINT = (typeof window !== 'undefined' && window.QDEV_HOST_ENDPOINT) || { port: 8017 };
    const ROW_PREFIX = 'qdev:';
    const ERROR_KEY = ROW_PREFIX + '!';
    const ID_RE = /^[A-Za-z][A-Za-z0-9_-]{0,31}$/;
    const GROUP = 32; // after PCI devices (30), before serial ports (35)

    // Behind QSM Direct's TCP 8006 gateway (qsm-pve-direct-gateway from exp230) the
    // node service is published under /qdev-host/ of the page's own origin, so a
    // browser that reaches only port 8006 can use it, with the certificate it has
    // already accepted for the page.  Only one answer means the gateway has no
    // such route: pveproxy itself answering the path (an older gateway passes
    // every path to it).  Then the panel uses the service's own port for the rest
    // of the page's life.  A failed or timed-out request, or an error page of
    // HAProxy (it sends no Server header), says nothing about the route: the
    // request is retried once and the next refresh uses the gateway again.
    const GATEWAY_PREFIX = '/qdev-host';
    let viaGateway = !!(typeof window !== 'undefined' && window.QSM_DIRECT_ENDPOINT && window.QSM_DIRECT_ENDPOINT.gateway);
    const portOrigin = () => {
        const address = new URL(location.origin || `https://${location.hostname}`);
        address.port = String(ENDPOINT.port);
        return address.origin;
    };
    const serviceOrigin = () => (viaGateway ? `${location.origin}${GATEWAY_PREFIX}` : portOrigin());
    const serverOf = (response) => (response && response.headers.get('Server')) || '';
    const fromService = (response) => !!response
        && (/^qdev-host-api\b/.test(serverOf(response)) || response.headers.get('X-QDev-Host') === '1');
    // pveproxy (Server: pve-api-daemon/...) or another web server answered instead of the service
    const otherServer = (response) => !!response && !fromService(response) && serverOf(response) !== '';
    const warn = (...args) => { if (typeof console !== 'undefined') { console.warn('qdev-host:', ...args); } };
    const request = async (method, path, params) => {
        const cookieName = (Proxmox.Setup && Proxmox.Setup.auth_cookie_name) || 'PVEAuthCookie';
        const ticket = Ext.util.Cookies.get(cookieName);
        const user = Proxmox.UserName;
        if (!ticket || !user) { throw new Error('not authenticated'); }
        const headers = { 'Authorization': `Bearer ${ticket}`, 'X-QDev-User': user };
        // Through the gateway the request is same-origin and goes with the page's own
        // credentials mode, so the browser sends it on the page's connections.  A page
        // opened by address while the certificate names the node (the user accepted the
        // warning) is otherwise unusable: Chrome keeps requests without credentials on
        // separate connections and does not apply the accepted warning to them, so their
        // TLS handshake fails and fetch reports "Failed to fetch".  The PVE cookie that
        // then comes along is ignored by the service, which authorises only the
        // Authorization header.  The service's own port is another origin: no cookie.
        const options = (gateway) => {
            const value = { method, mode: 'cors', cache: 'no-store', headers,
                credentials: gateway ? 'same-origin' : 'omit',
                signal: AbortSignal.timeout(method === 'GET' ? 15000 : 90000) };
            if (method !== 'GET' && params) {
                headers['Content-Type'] = 'application/json';
                value.body = JSON.stringify(params);
            }
            return value;
        };
        // Set when no answer of the service came back: a network error, a timeout, or,
        // through the gateway, a reply of pveproxy or HAProxy.  On the service's own
        // port only the service can answer (and its Server header is not visible to a
        // cross-origin script anyway).
        let failure = null;
        const TIMEOUT = 'no answer in time';
        const send = async () => {
            const gateway = viaGateway;
            const url = `${serviceOrigin()}${path}`;
            failure = null;
            try {
                const response = await fetch(url, options(gateway));
                if (gateway && !fromService(response)) {
                    failure = `HTTP ${response.status}${serverOf(response) ? ` from ${serverOf(response)}` : ''}`;
                    warn(`${method} ${url}: the node service did not answer (${failure})`);
                }
                return response;
            } catch (error) {
                failure = error && error.name === 'TimeoutError' ? TIMEOUT : String((error && error.message) || error);
                warn(`${method} ${url}: ${failure}`);
                return null;
            }
        };
        let response = await send();
        if (viaGateway && otherServer(response)) {
            // the gateway has no /qdev-host/ route, so the service has not seen the request
            warn(`the TCP 8006 gateway has no ${GATEWAY_PREFIX}/ route; using ${portOrigin()} from now on`);
            viaGateway = false;
            response = await send();
        } else if (method === 'GET' && failure && failure !== TIMEOUT) {
            response = await send(); // a dropped connection or a passing gateway error
        }
        if (failure) {
            const where = viaGateway ? `through the TCP 8006 gateway (${serviceOrigin()})` : `at ${serviceOrigin()}`;
            const error = new Error(`qdev-host node service did not answer ${where}: ${failure}`);
            error.unreachable = true;
            error.viaGateway = viaGateway;
            throw error;
        }
        const body = await response.json().catch(() => ({}));
        if (!response.ok) {
            const error = new Error(body.message || body.errors || `HTTP ${response.status}`);
            error.status = response.status;
            throw error;
        }
        return body.data;
    };
    const errorText = (error) => Ext.htmlEncode(error && error.message ? error.message : String(error));
    const showError = (error) => Ext.Msg.alert(gettext('Error'), errorText(error));
    // The latest node service answer per VM, for the Edit dialog that PVE opens itself.
    const latestInfo = {};
    // QEMU's own devices on the VM's TB bus (hot-plug PCIe root ports with Thunderbolt
    // ACPI properties): added in PVE's own PCI, Network and USB dialogs (Bus); a USB
    // controller comes with a USB device (Bus "TB bus, new USB controller"), and its
    // row opens the qdev-host Device dialog for the port count
    const TB_KINDS = {
        'tb-pci': { label: 'PCI Device', editor: 'PVE.qemu.PCIEdit', icon: 'cube', prefix: 'tbpci' },
        'tb-net': { label: 'Network Device', editor: 'PVE.qemu.NetworkEdit', icon: 'exchange', prefix: 'tbnet' },
        'tb-xhci': { label: 'USB Controller', editor: 'PVE.qdevHost.DeviceEdit', icon: 'usb', prefix: 'tbxhci' },
        'tb-usb': { label: 'USB Device', editor: 'PVE.qemu.USBEdit', icon: 'usb', prefix: 'tbusb' },
    };
    const TB_ORDER = ['tb-xhci', 'tb-usb', 'tb-pci', 'tb-net'];
    const stateText = (dev, info) => {
        if (dev.state === 'attached') { return gettext('attached') + (dev.pci ? ` (${dev.pci})` : ''); }
        if (dev.kind === 'tb') {
            if (info && !info.running) { return 'present from the VM start'; }
            return dev.needs_restart ? 'defined, the TB bus appears after the next VM start' : 'not attached';
        }
        if (dev.kind === 'vhost-user-gpu') {
            if (dev.needs_restart) { return 'defined, present from the next VM start'; }
            return dev.state === 'process' ? 'GPU process running' : 'starts with the VM';
        }
        if (dev.addr) {
            if (dev.needs_restart) { return 'defined, present from the next VM start'; }
            return dev.state === 'process' ? 'process running' : 'starts with the VM';
        }
        if (dev.state === 'process') {
            return dev.needs_restart ? 'process running, root port appears after the next VM start'
                : 'process running, not attached';
        }
        return dev.needs_restart ? 'defined, attaches after the next VM start' : gettext('stopped');
    };
    const describe = (dev, info) => {
        if (dev.kind === 'tb') {
            const where = dev.plugin === 'tb-usb' ? `on ${dev.bus}` : `TB port ${dev.bus}`;
            return `${where}${dev.args ? `, ${dev.args}` : ''} — ${stateText(dev, info)}`;
        }
        let text = dev.plugin;
        if (/^qdev-tb\d$/.test(dev.bus || '')) { text += `, TB port ${dev.bus}`; }
        if (dev.addr) { text += `, slot ${dev.addr}`; }
        if (dev.args) { text += `, ${dev.args}`; }
        if (dev.kms) { text += `, kms=${dev.kms}`; }
        if (dev.display === false && dev.kind !== 'vhost-user-gpu') { text += ', no Display1'; }
        if (dev.persistent) { text += ', persistent'; }
        Object.keys(dev.options || {}).forEach((name) => { text += `, ${name}=${dev.options[name]}`; });
        if (dev.extra) { text += ', extra options'; }
        text = `${text} — ${stateText(dev, info)}`;
        return dev.warning ? `${text} — ${dev.warning}: open and save it before the next start` : text;
    };

    const TB_HINT = 'The device goes to a free port of the VM\'s TB bus (hot-plug PCIe ports with Thunderbolt ACPI '
        + 'properties). The bus is added to the VM\'s <i>args</i> and exists after the next VM start; until then '
        + 'the device stays defined.';
    const showMessages = (result) => {
        const messages = (result && result.messages) || [];
        if (messages.some((m) => /next VM start|VM is stopped|not attached|^note:|plugged again|failed|not released/.test(m))) {
            // the request itself succeeded: an information box, a warning only when a step failed
            const failed = messages.some((m) => /failed|not released/.test(m));
            Ext.Msg.show({
                title: 'qdev-host', msg: messages.map(Ext.htmlEncode).join('<br>'), buttons: Ext.Msg.OK,
                icon: failed ? Ext.Msg.WARNING : Ext.Msg.INFO,
            });
        }
    };

    // "a=1,dev=/dev/x,/dev/y" as [[name, value], ...]; a part without "=" continues the value before it
    const splitArgs = (text) => {
        const out = [];
        String(text || '').split(',').forEach((part) => {
            const i = part.indexOf('=');
            if (i > 0) { out.push([part.slice(0, i), part.slice(i + 1)]); } else if (part && out.length) { out[out.length - 1][1] += `,${part}`; }
        });
        return out;
    };
    const comboOf = (config, choices) => Ext.apply({
        xtype: 'combobox', editable: false, queryMode: 'local', displayField: 'label', valueField: 'value',
        store: { fields: ['value', 'label'], data: choices.map((c) => ({ value: c[0], label: c[1] })) },
    }, config);
    const maxWindowHeight = () => Math.max(400, Ext.getBody().getViewSize().height - 40);

    // ---- Add dialog ------------------------------------------------------
    Ext.define('PVE.qdevHost.DeviceEdit', {
        extend: 'Proxmox.window.Edit',
        subject: 'qdev-host Device',
        isCreate: true,
        isAdd: true,
        width: 600,
        scrollable: 'y',
        url: '/qdev-host', // unused: submit() below talks to the node service
        qdevInfo: null,
        qdevVmid: null,
        qdevResult: null,
        fieldDefaults: { labelWidth: 130 },

        autoLoad: false,

        initComponent: function () {
            const me = this;
            // PVE's Edit button and double click open this class with confid "qdev:ID"
            const editId = me.confid && String(me.confid).startsWith(ROW_PREFIX) ? String(me.confid).slice(ROW_PREFIX.length) : null;
            if (editId) {
                me.isCreate = false;
                me.isAdd = false;
                me.qdevVmid = me.qdevVmid || Number(me.pveSelNode && me.pveSelNode.data && me.pveSelNode.data.vmid);
                me.qdevInfo = me.qdevInfo || latestInfo[me.qdevVmid];
            }
            const info = me.qdevInfo || {};
            const editDev = editId ? (info.devices || []).find((d) => d.id === editId) : null;
            if (editId && !editDev) {
                me.items = [{ xtype: 'displayfield', value: 'The device list is not loaded yet; close this window and try again.' }];
                me.callParent();
                return;
            }
            me.qdevEditDev = editDev;
            const editPairs = splitArgs(editDev && editDev.args);
            const editArgs = Object.fromEntries(editPairs);
            me.maxHeight = maxWindowHeight();
            // devices that PVE's own dialogs add (p.dialog) are not offered here, only edited
            const plugins = (info.plugins || []).filter((p) => (editDev ? p.name === editDev.plugin : !p.dialog));
            const used = new Set((info.devices || []).map((d) => d.id));
            const freeId = (plugin) => {
                const base = String(plugin || 'qdev').replace(/[^A-Za-z0-9]/g, '').toLowerCase() || 'qdev';
                let n = 0;
                while (used.has(`${base}${n}`)) { n++; }
                return `${base}${n}`;
            };
            const argsPanel = Ext.create('Ext.container.Container', {
                layout: 'anchor', defaults: { anchor: '100%' }, items: [],
            });
            const fieldSet = (itemId, title) => Ext.create('Ext.form.FieldSet', {
                itemId, title, collapsible: true, collapsed: true, layout: 'anchor', defaults: { anchor: '100%' },
                fieldDefaults: { labelWidth: 170 },
            });
            // known arguments the plugin's own description lacks, and any other by name
            const morePanel = fieldSet('qdevMoreArgs', 'More plugin arguments');
            // options of the qdev-host process itself
            const hostPanel = fieldSet('qdevHostOptions', 'Device process options');
            const buildHost = (vfioUser) => {
                hostPanel.removeAll();
                hostPanel.setHidden(!vfioUser);
                if (!vfioUser) { return; }
                const options = (editDev && editDev.options) || {};
                (info.host_options || []).forEach((opt) => {
                    const common = { fieldLabel: opt.label, qdevOption: opt.name, submitValue: false, allowBlank: true,
                        emptyText: opt.hint || '', autoEl: { 'data-qtip': Ext.htmlEncode(`--${opt.name}${opt.hint ? `: ${opt.hint}` : ''}`) } };
                    const value = options[opt.name];
                    if (opt.type === 'bool') {
                        hostPanel.add(Ext.apply(common, { xtype: 'proxmoxcheckbox', checked: value === '1', boxLabel: opt.hint || '' }));
                    } else if (opt.type === 'int') {
                        hostPanel.add(Ext.apply(common, { xtype: 'proxmoxintegerfield', minValue: opt.min, maxValue: opt.max, value }));
                    } else {
                        hostPanel.add(Ext.apply(common, { xtype: 'textfield', value: value || '',
                            regex: new RegExp(`^(?:${opt.pattern})$`), regexText: opt.hint || '' }));
                    }
                });
                hostPanel.add({
                    xtype: 'textfield', itemId: 'qdevExtra', fieldLabel: 'Other options', submitValue: false,
                    value: (editDev && editDev.extra) || '', disabled: !info.may_extra,
                    emptyText: info.may_extra ? '--qemu-console=1 ...' : 'only root@pam may set them',
                    autoEl: { 'data-qtip': 'Any other option of qdev-host (qdev-host --help), as on its command line' },
                });
                if (Object.keys(options).length || (editDev && editDev.extra)) { hostPanel.expand(); }
            };
            const buildArgs = (plugin) => {
                argsPanel.removeAll();
                morePanel.removeAll();
                const def = plugins.find((p) => p.name === plugin);
                const spec = (def && def.args) || [];
                const current = (name, fallback) => (editDev && editArgs[name] !== undefined ? editArgs[name] : fallback);
                const vfioUser = !def || !def.kind || def.kind === 'vfio-user';
                const known = new Set();
                let moreSet = false;
                spec.forEach((arg) => {
                    known.add(arg.name);
                    // the choice that replaced this older argument shows and rewrites it
                    if (arg.legacy) { known.add(arg.legacy.name); }
                    (arg.alias || []).forEach((name) => {
                        known.add(name);
                        if (editArgs[name] !== undefined && editArgs[arg.name] === undefined) { editArgs[arg.name] = editArgs[name]; }
                    });
                    const panel = arg.more ? morePanel : argsPanel;
                    if (arg.more && editArgs[arg.name] !== undefined) { moreSet = true; }
                    // an argument the edited device does not have stays unset: the plugin's default applies
                    const preset = editDev ? '' : arg.default;
                    const common = { name: `arg_${arg.name}`, fieldLabel: arg.label || arg.name, qdevArg: arg.name,
                        qdevType: arg.type, emptyText: arg.hint || '', submitValue: false, allowBlank: true };
                    if (arg.hint) { common.autoEl = { 'data-qtip': arg.hint }; }
                    if (arg.type === 'int') {
                        if (!common.emptyText && arg.default !== undefined) { common.emptyText = String(arg.default); }
                        panel.add(Ext.apply(common, { xtype: 'proxmoxintegerfield', minValue: arg.min,
                            maxValue: arg.max, value: current(arg.name, preset) }));
                    } else if (arg.type === 'bool') {
                        const value = current(arg.name, arg.default ? '1' : '0');
                        panel.add(Ext.apply(common, { xtype: 'proxmoxcheckbox', checked: value === true || value === '1' }));
                    } else if (arg.type === 'choice') {
                        // a choice may replace an older argument (`legacy`): show what that one meant
                        let value = current(arg.name, undefined);
                        if (value === undefined && editDev && arg.legacy && editArgs[arg.legacy.name] !== undefined) {
                            value = (arg.legacy.map || {})[editArgs[arg.legacy.name]];
                        }
                        if (value === undefined) { value = arg.default !== undefined ? arg.default : ''; }
                        const choices = arg.choices || [];
                        // a value set by hand that the description does not list stays selectable
                        panel.add(comboOf(Ext.apply(common, { value }),
                            choices.some((c) => c[0] === value) ? choices : choices.concat([[value, value]])));
                    } else if (arg.type === 'render') {
                        panel.add(Ext.apply(common, {
                            xtype: 'combobox', editable: true, queryMode: 'local', displayField: 'label', valueField: 'path',
                            value: current(arg.name, preset || ''),
                            store: { fields: ['path', 'label'], data: (info.render_nodes || []).map((n) => ({ path: n.path, label: `${n.path} (${n.driver}, ${n.pci})` })) },
                        }));
                    } else {
                        panel.add(Ext.apply(common, { xtype: 'textfield', value: current(arg.name, preset || '') }));
                    }
                });
                // everything else the device was given stays, and any argument can be given by name
                const other = editPairs.filter((p) => !known.has(p[0])).map((p) => `${p[0]}=${p[1]}`).join(',');
                morePanel.setHidden(!vfioUser);
                morePanel.add({
                    xtype: 'textfield', itemId: 'qdevOtherArgs', fieldLabel: 'Other arguments', submitValue: false,
                    value: other, emptyText: 'name=value,name=value', regex: /^[^\s=,]+=[^\s]*$/, regexText: 'name=value,name=value',
                });
                if (other || moreSet) { morePanel.expand(); }
                buildHost(vfioUser);
                const descr = me.down('#qdevPluginDescr');
                if (descr) { descr.setValue(def && def.description ? Ext.htmlEncode(def.description) : ''); }
                // fields a plugin kind does not use (a GPU of QEMU's display has no KMS output of its own)
                const fields = (def && def.fields) || { kms: true, display: true, persistent: true };
                ['kms', 'display', 'persistent'].forEach((name) => {
                    const field = me.down(`[name=${name}]`);
                    if (field) { field.setHidden(!fields[name]); field.setDisabled(!fields[name]); }
                });
                const portHint = me.down('#qdevPortHint');
                if (portHint) { portHint.setHidden(!!editDev || !!(info.tb && info.tb.in_args)); }
            };
            const first = editDev ? editDev.plugin : (plugins.length ? plugins[0].name : '');
            me.items = [
                {
                    xtype: 'proxmoxKVComboBox', name: 'plugin', fieldLabel: gettext('Plugin'),
                    comboItems: plugins.map((p) => [p.name, p.title && p.title !== p.name ? `${p.name} — ${p.title}` : p.name]),
                    value: first, allowBlank: false, disabled: !plugins.length || !!editDev,
                    listeners: {
                        change: (field, value) => {
                            buildArgs(value);
                            const idField = me.down('[name=id]');
                            if (idField && !idField.qdevTouched) { idField.suspendEvents(); idField.setValue(freeId(value)); idField.resumeEvents(); }
                        },
                    },
                },
                { xtype: 'displayfield', itemId: 'qdevPluginDescr', fieldLabel: ' ', labelSeparator: '', value: '' },
                {
                    xtype: 'textfield', name: 'id', fieldLabel: gettext('Device ID'), allowBlank: false,
                    regex: ID_RE, regexText: 'letters, digits, "-" and "_", starting with a letter (max 32)',
                    value: editDev ? editDev.id : freeId(first), readOnly: !!editDev,
                    listeners: { change: (field) => { field.qdevTouched = true; } },
                },
                editDev ? { xtype: 'displayfield', fieldLabel: 'Port', value: Ext.htmlEncode(editDev.bus || '') } : {
                    xtype: 'combobox', itemId: 'qdevPort', fieldLabel: 'Port', editable: true, queryMode: 'local', submitValue: false,
                    displayField: 'label', valueField: 'value', value: '', emptyText: 'a free port of the TB bus',
                    regex: /^[A-Za-z0-9_.-]{1,32}$/, regexText: 'the ID of a PCIe port in this VM',
                    store: { fields: ['value', 'label'], data: ((info.tb && info.tb.free) || []).map((p) => ({ value: p, label: p })) },
                    autoEl: { 'data-qtip': 'A TB port (qdev-tbN), or another PCIe port of the VM such as ich9-pcie-port-1' },
                },
                argsPanel,
                {
                    xtype: 'combobox', name: 'kms', fieldLabel: 'KMS output', editable: true, queryMode: 'local',
                    displayField: 'label', valueField: 'spec', allowBlank: true,
                    emptyText: gettext('none') + ' (Display1 only)',
                    value: editDev ? (editDev.kms || '') : '',
                    store: { fields: ['spec', 'label'], data: (info.kms_outputs || []).map((o) => ({ spec: o.spec, label: `${o.spec} (${o.status})` })) },
                    autoEl: { 'data-qtip': 'Show the device scanout on a physical connector of this node: /dev/dri/cardN:CONNECTOR' },
                },
                {
                    xtype: 'proxmoxcheckbox', name: 'display', fieldLabel: 'Display1 export', checked: editDev ? editDev.display !== false : true,
                    boxLabel: 'export the scanout over org.qemu.Display1 (QSM Direct)',
                },
                {
                    xtype: 'proxmoxcheckbox', name: 'persistent', fieldLabel: gettext('Persistent'), checked: editDev ? !!editDev.persistent : false,
                    boxLabel: 'keep the device process running while the VM is stopped',
                },
                morePanel,
                hostPanel,
                {
                    xtype: 'displayfield', fieldLabel: ' ', labelSeparator: '', userCls: 'pmx-hint', itemId: 'qdevPortHint',
                    hidden: !!(info.tb && info.tb.in_args) || !!editDev, value: TB_HINT,
                },
            ];
            me.callParent();
            buildArgs(first);
            // an opened section makes the window higher: keep all of it on the screen
            me.on('resize', () => me.center());
        },

        submit: function () {
            const me = this;
            const form = me.formPanel.getForm();
            if (!form.isValid()) { return; }
            const field = (name) => me.down(`[name=${name}]`);
            const args = [];
            const given = new Set(splitArgs(me.qdevEditDev && me.qdevEditDev.args).map((p) => p[0]));
            me.formPanel.query('[qdevArg]').forEach((f) => {
                const value = f.getValue();
                if (f.xtype === 'proxmoxcheckbox' && !value && !given.has(f.qdevArg)) {
                    // an unticked box the device did not have stays out unless the plugin's default is on
                    const def = (me.qdevInfo.plugins || []).find((p) => p.name === field('plugin').getValue());
                    const spec = def && (def.args || []).find((a) => a.name === f.qdevArg);
                    if (!spec || !spec.default) { return; }
                }
                if (value === '' || value === null || value === undefined) { return; }
                if (f.xtype === 'proxmoxcheckbox') { args.push(`${f.qdevArg}=${value ? 1 : 0}`); return; }
                args.push(`${f.qdevArg}=${value}`);
            });
            const other = me.down('#qdevOtherArgs');
            if (other && other.getValue()) { args.push(other.getValue().trim()); }
            const body = {
                id: field('id').getValue(), plugin: field('plugin').getValue(), args: args.join(','),
                kms: field('kms').getValue() || null, display: !!field('display').getValue(),
                persistent: !!field('persistent').getValue(),
            };
            const edit = me.qdevEditDev;
            const port = me.down('#qdevPort');
            if (port && port.getValue()) { body.bus = port.getValue(); }
            const hostFields = me.formPanel.query('[qdevOption]');
            if (hostFields.length) {
                body.options = {};
                hostFields.forEach((f) => {
                    const value = f.getValue();
                    if (value !== '' && value !== null && value !== undefined && value !== false) {
                        body.options[f.qdevOption] = f.xtype === 'proxmoxcheckbox' ? true : String(value);
                    }
                });
                const extra = me.down('#qdevExtra');
                if (extra && !extra.isDisabled()) { body.extra = extra.getValue() || ''; }
            }
            if (edit) { delete body.id; delete body.plugin; }
            me.setLoading(gettext('Please wait...'));
            const call = edit
                ? request('PUT', `/api/v1/vms/${me.qdevVmid}/devices/${encodeURIComponent(edit.id)}`, body)
                : request('POST', `/api/v1/vms/${me.qdevVmid}/devices`, body);
            call.then((result) => {
                me.setLoading(false);
                me.qdevResult = result;
                me.close();
                showMessages(result);
            }).catch((error) => {
                me.setLoading(false);
                showError(error);
            });
        },
    });

    // ---- Settings of the VM: TB bus, policies, extra displays ------------
    Ext.define('PVE.qdevHost.SettingsEdit', {
        extend: 'Proxmox.window.Edit',
        isCreate: false,
        autoLoad: false,
        width: 600,
        url: '/qdev-host', // unused, as in DeviceEdit
        fieldDefaults: { labelWidth: 170 },
        qdevMethod: 'PUT',
        qdevPath: null,   // below /api/v1/vms/VMID
        qdevBody: null,   // (window) => the request's body
        submit: function () {
            const me = this;
            if (!me.formPanel.getForm().isValid()) { return; }
            me.setLoading(gettext('Please wait...'));
            request(me.qdevMethod, `/api/v1/vms/${me.qdevVmid}/${me.qdevPath}`, me.qdevBody(me)).then((result) => {
                me.setLoading(false);
                me.close();
                showMessages(result);
            }).catch((error) => {
                me.setLoading(false);
                showError(error);
            });
        },
    });
    const valueOf = (win, name) => win.down(`[name=${name}]`).getValue();
    const NEXT_START = { xtype: 'displayfield', userCls: 'pmx-hint', value: 'Changes apply from the next VM start.' };
    const editBus = (config, info) => {
        const tb = info.tb || {};
        const set = tb.settings || {};
        const reserve = (name, label, preset) => ({
            xtype: 'combobox', name, fieldLabel: label, editable: true, queryMode: 'local', displayField: 'label', valueField: 'value',
            value: set[name] === '' ? 'qemu' : set[name], allowBlank: false,
            regex: /^(?:qdev-host's.*|QEMU's.*|default|qemu|[0-9]+[KMG]?)$/, regexText: 'a size such as 32M',
            store: { fields: ['value', 'label'], data: [
                { value: 'default', label: `qdev-host's default (${preset}; QEMU's for macOS)` }, { value: 'qemu', label: "QEMU's default" }] },
        });
        const size = (win, name) => { const v = valueOf(win, name); return v === 'qemu' ? '' : v; };
        return Ext.create('PVE.qdevHost.SettingsEdit', Ext.apply({
            title: 'TB bus', qdevPath: 'tb',
            items: [
                { xtype: 'proxmoxintegerfield', name: 'ports', fieldLabel: 'Ports', minValue: 1, maxValue: tb.max_ports, value: tb.ports, allowBlank: false },
                comboOf({ name: 'acpi', fieldLabel: 'ACPI properties', value: set.acpi }, [['auto', `Automatic (now: ${tb.acpi})`],
                    ['thunderbolt', 'Thunderbolt'], ['hotplug', 'Hot-plug'], ['none', gettext('None')]]),
                comboOf({ name: 'hotplug', fieldLabel: 'Hot-plug', value: set.hotplug }, [['auto', `Automatic (now: ${tb.hotplug})`],
                    ['native', 'PCIe native (macOS needs it)'], ['acpi', 'ACPI (QEMU\'s q35 default)']]),
                comboOf({ name: 'power_controller', fieldLabel: 'Slot power controller', value: set.power_controller },
                    [['default', `Automatic (now: ${tb.power_controller})`], ['on', gettext('On')], ['off', gettext('Off')]]),
                reserve('io_reserve', 'I/O window per port', '0'),
                reserve('mem_reserve', 'Memory window per port', '32M'),
                reserve('pref64_reserve', 'Prefetchable window per port', '1G'),
                Ext.apply({}, tb.enabled ? {} : { value: 'OK adds the bus to the VM. It exists from the next VM start.' }, NEXT_START),
            ],
            qdevBody: (win) => ({
                ports: valueOf(win, 'ports'), acpi: valueOf(win, 'acpi'), hotplug: valueOf(win, 'hotplug'),
                power_controller: valueOf(win, 'power_controller'), io_reserve: size(win, 'io_reserve'),
                mem_reserve: size(win, 'mem_reserve'), pref64_reserve: size(win, 'pref64_reserve'),
            }),
            isCreate: !tb.enabled, submitText: tb.enabled ? undefined : gettext('Add'),
        }, config));
    };
    const editPolicies = (config, info) => {
        const now = info.policies;
        const live = (p) => (p.live && p.live !== p.policy ? ` (the running VM: ${p.live})` : '');
        const keyFields = (win) => ['keys', 'hold_ms'].forEach((name) => win.down(`[name=${name}]`).setDisabled(valueOf(win, 'powerdown') !== 'keys'));
        return Ext.create('PVE.qdevHost.SettingsEdit', Ext.apply({
            title: 'Reboot and shutdown', qdevPath: 'policies',
            items: [
                comboOf({ name: 'reboot', fieldLabel: `Reboot in the guest${live(now.reboot)}`, value: now.reboot.policy }, [
                    ['reset', 'Reset inside the running QEMU (default)'], ['cold', 'Cold restart: new QEMU, new device processes']]),
                comboOf({ name: 'powerdown', fieldLabel: `Shutdown from PVE${live(now.powerdown)}`, value: now.powerdown.policy,
                    listeners: { change: (field) => keyFields(field.up('window')) } }, [
                    ['none', "QEMU's power button (default)"], ['keys', 'Key combination through the v-aux keyboard']]),
                { xtype: 'textfield', name: 'keys', fieldLabel: 'Key combination', value: now.powerdown.keys, maxLength: 120,
                    emptyText: 'control+option+command+power', regex: /^[A-Za-z0-9_:-]+(?:\+[A-Za-z0-9_:-]+)*$/, regexText: 'control+option+command+power' },
                { xtype: 'proxmoxintegerfield', name: 'hold_ms', fieldLabel: 'Held for (ms)', minValue: 0, maxValue: 10000, value: now.powerdown.hold_ms },
                NEXT_START,
            ],
            listeners: { afterrender: keyFields },
            qdevBody: (win) => {
                const body = {};
                if (valueOf(win, 'reboot') !== now.reboot.policy) { body.reboot = valueOf(win, 'reboot'); }
                const powerdown = valueOf(win, 'powerdown');
                const keys = valueOf(win, 'keys') || '';
                const hold = valueOf(win, 'hold_ms');
                if (powerdown !== now.powerdown.policy || (powerdown === 'keys' && (keys !== now.powerdown.keys || hold !== now.powerdown.hold_ms))) {
                    body.powerdown = powerdown;
                    if (powerdown === 'keys') { body.keys = keys; body.hold_ms = hold; }
                }
                return body;
            },
        }, config));
    };
    const editDisplays = (config, info) => {
        const now = info.displays;
        const names = now.available.map((c) => c.name).concat(now.connectors.filter((n) => !now.available.some((c) => c.name === n)));
        const status = Object.fromEntries(now.available.map((c) => [c.name, c.status]));
        return Ext.create('PVE.qdevHost.SettingsEdit', Ext.apply({
            title: 'Extra host displays', qdevPath: 'displays',
            items: [
                { xtype: 'textfield', name: 'source', fieldLabel: 'Display source', value: now.source, regex: ID_RE, allowBlank: false,
                    autoEl: { 'data-qtip': 'The GPU device of this VM whose KMS card and display slots are used' } },
                { xtype: 'tagfield', name: 'connectors', fieldLabel: 'Monitors', queryMode: 'local', displayField: 'label', valueField: 'value',
                    value: now.connectors, emptyText: gettext('none'), filterPickList: true, forceSelection: false, createNewOnEnter: true,
                    store: { fields: ['value', 'label'], data: names.map((n) => ({ value: n, label: status[n] ? `${n} (${status[n]})` : n })) } },
                { xtype: 'proxmoxcheckbox', name: 'kms_copy', fieldLabel: 'Always copy', checked: now.kms_copy, boxLabel: 'no zero-copy scanout' },
                { xtype: 'displayfield', userCls: 'pmx-hint', hidden: !now.error, value: Ext.htmlEncode(now.error || '') },
                Ext.apply({}, { value: 'The first monitor shows the guest\'s second display, and so on. Changes apply from the next VM start.' }, NEXT_START),
            ],
            qdevBody: (win) => ({ source: valueOf(win, 'source'), connectors: valueOf(win, 'connectors') || [], kms_copy: !!valueOf(win, 'kms_copy') }),
        }, config));
    };

    const addDisk = (config, info, disks) => {
        const used = new Set((info.devices || []).concat(info.blk || []).map((d) => d.id));
        let n = 0;
        while (used.has(`disk${n}`)) { n++; }
        const free = disks.filter((d) => !d.in_use);
        const label = (d) => `${d.path} — ${[d.model, Proxmox.Utils.format_size(d.size), d.serial].filter(Boolean).join(', ')}`;
        return Ext.create('PVE.qdevHost.SettingsEdit', Ext.apply({
            title: 'Attach a host disk', qdevMethod: 'POST', qdevPath: 'disks', isCreate: true, submitText: gettext('Add'),
            items: [
                { xtype: 'combobox', name: 'device', fieldLabel: 'Disk', editable: true, queryMode: 'local', displayField: 'label', valueField: 'value',
                    allowBlank: false, emptyText: free.length ? '' : 'every disk of this node is in use',
                    store: { fields: ['value', 'label'], data: free.map((d) => ({ value: d.path, label: label(d) })) } },
                { xtype: 'textfield', name: 'id', fieldLabel: gettext('Device ID'), value: `disk${n}`, allowBlank: false, regex: ID_RE },
                { xtype: 'combobox', name: 'bus', fieldLabel: 'Port', editable: false, queryMode: 'local', displayField: 'value', valueField: 'value',
                    emptyText: 'a free port of the TB bus', store: { fields: ['value'], data: ((info.tb && info.tb.free) || []).map((p) => ({ value: p })) } },
                { xtype: 'textfield', name: 'serial', fieldLabel: 'Serial', maxLength: 20, emptyText: "the disk's own" },
                { xtype: 'proxmoxcheckbox', name: 'ro', fieldLabel: gettext('Read-only') },
                { xtype: 'displayfield', userCls: 'pmx-hint', value: 'The running VM gets the whole disk until it stops or the disk is removed here; '
                    + 'it is not kept in the configuration. Disks in use on this node are not listed; one that another VM uses is not recognised.' },
            ],
            qdevBody: (win) => ({ device: valueOf(win, 'device'), id: valueOf(win, 'id'), bus: valueOf(win, 'bus') || '', serial: valueOf(win, 'serial') || '', ro: !!valueOf(win, 'ro') }),
        }, config));
    };

    // ---- Hardware panel rows ------------------------------------------
    Ext.define('PVE.qdevHost.HardwareViewOverlay', {
        override: 'PVE.qemu.HardwareView',
        initComponent: function () {
            const me = this;
            me.callParent();
            const vmid = Number(me.pveSelNode && me.pveSelNode.data && me.pveSelNode.data.vmid);
            if (!vmid || !me.rstore || !me.rows) { return; }
            const caps = Ext.state.Manager.get('GuiCap') || {};
            const mayEdit = !!(caps.vms && caps.vms['VM.Config.HWType']);
            me.qdevInfo = null;
            me.qdevError = null;
            let inflight = null;
            let shown = '';

            const clearRows = (store) => {
                const stale = [];
                store.each((record) => { if (String(record.getId()).startsWith(ROW_PREFIX)) { stale.push(record); } });
                if (stale.length) { store.remove(stale); }
                Object.keys(me.rows).forEach((key) => { if (key.startsWith(ROW_PREFIX)) { delete me.rows[key]; } });
            };
            const addRows = (store) => {
                clearRows(store);
                if (me.qdevInfo && Array.isArray(me.qdevInfo.devices)) {
                    me.qdevInfo.devices.forEach((dev, index) => {
                        const key = ROW_PREFIX + dev.id;
                        const tb = TB_KINDS[dev.plugin];
                        me.rows[key] = {
                            group: GROUP, order: tb ? 100 + TB_ORDER.indexOf(dev.plugin) * 50 + index : index,
                            header: tb ? `${tb.label} (${dev.id})` : `qdev-host (${dev.id})`,
                            iconCls: tb ? tb.icon : (dev.kms ? 'television' : 'microchip'),
                            never_delete: !mayEdit,
                            editor: mayEdit ? (tb ? tb.editor : 'PVE.qdevHost.DeviceEdit') : undefined,
                            renderer: (value) => Ext.htmlEncode(value),
                        };
                        store.add({ key, value: describe(dev, me.qdevInfo) });
                    });
                    (me.qdevInfo.blk || []).forEach((disk, index) => {
                        const key = `${ROW_PREFIX}disk:${disk.id}`;
                        me.rows[key] = {
                            group: GROUP, order: 400 + index, header: `Host Disk (${disk.id})`, iconCls: 'hdd-o',
                            never_delete: !me.qdevInfo.may_extra, renderer: (value) => Ext.htmlEncode(value),
                        };
                        store.add({ key, value: `${disk.port ? `TB port ${disk.port}` : 'being unplugged'}${disk.ro ? ', read-only' : ''} — until the VM stops` });
                    });
                } else if (me.qdevError) {
                    me.rows[ERROR_KEY] = {
                        group: GROUP, header: 'qdev-host', iconCls: 'exclamation-triangle', never_delete: true,
                        renderer: (value, metaData) => {
                            if (me.qdevUnreachable && me.qdevUnreachableViaGateway) {
                                // the page's own origin and certificate: nothing to accept in the browser
                                metaData.tdAttr = `data-qtip="${Ext.htmlEncode('Retried at the next refresh. On the node: systemctl status qdev-host-api; qsm-pve-direct-gateway routes')}"`;
                            } else if (me.qdevUnreachable) {
                                metaData.tdAttr = `data-qtip="${Ext.htmlEncode('If the browser does not trust the certificate of ' + serviceOrigin() + ', open it once to accept it, then reload this page')}"`;
                                return `${Ext.htmlEncode(value)} — <a href="${Ext.htmlEncode(serviceOrigin())}/" target="_blank" rel="noopener">${gettext('open')} ${Ext.htmlEncode(serviceOrigin())}</a>`;
                            }
                            return Ext.htmlEncode(value);
                        },
                    };
                    store.add({ key: ERROR_KEY, value: me.qdevError });
                }
            };
            const refresh = () => {
                if (inflight) { return inflight; }
                inflight = request('GET', `/api/v1/vms/${vmid}`).then((info) => {
                    me.qdevInfo = info;
                    latestInfo[vmid] = info;
                    me.qdevError = null;
                    me.qdevUnreachable = false;
                }).catch((error) => {
                    me.qdevInfo = null;
                    me.qdevUnreachable = !!error.unreachable;
                    me.qdevUnreachableViaGateway = !!error.viaGateway;
                    me.qdevError = error.message;
                }).finally(() => {
                    inflight = null;
                    const addItem = me.down('#addQdev');
                    if (addItem) {
                        addItem.setDisabled(!mayEdit || !!(me.qdevInfo && me.qdevInfo.q35 === false) || !!me.qdevUnreachable);
                    }
                    if (me.qdevMenuState) { me.qdevMenuState(); }
                    const signature = JSON.stringify([me.qdevInfo && me.qdevInfo.devices, me.qdevInfo && me.qdevInfo.blk, me.qdevError]);
                    if (signature !== shown && !me.destroyed) {
                        shown = signature;
                        me.reload();
                    }
                });
                return inflight;
            };
            // Ahead of the grid's DiffStore copy, which listens to the same event.
            me.rstore.on('load', (store, _records, success) => {
                if (success === false) { return; }
                addRows(store);
                refresh();
            }, null, { priority: 1000 });

            // Remove on a qdev row goes to the node service instead of the VM config.
            const removeBtn = me.query('button').find((button) => button.RESTMethod && button.dangerous);
            if (removeBtn) {
                const stockHandler = removeBtn.handler;
                removeBtn.handler = function () {
                    const record = me.getSelectionModel().getSelection()[0];
                    const key = record && record.data ? String(record.data.key) : '';
                    if (!key.startsWith(ROW_PREFIX)) { return stockHandler.apply(this, arguments); }
                    const id = key.slice(ROW_PREFIX.length);
                    if (id.startsWith('disk:')) {
                        const disk = id.slice(5);
                        Ext.Msg.confirm(gettext('Confirm'), `Take the disk ${Ext.htmlEncode(disk)} from the running VM? Unmount it in the guest first.`, (answer) => {
                            if (answer === 'yes') { me.qdevAct('DELETE', `disks/${encodeURIComponent(disk)}`); }
                        });
                        return undefined;
                    }
                    const dev = ((me.qdevInfo && me.qdevInfo.devices) || []).find((d) => d.id === id) || {};
                    const box = Ext.create('Ext.window.MessageBox', { closeAction: 'destroy' });
                    const keep = Ext.create('Ext.form.field.Checkbox', { boxLabel: 'Keep its process running', hidden: !!dev.kind && dev.kind !== 'vfio-user' });
                    const purge = Ext.create('Ext.form.field.Checkbox', { boxLabel: 'Also remove the TB bus from the VM',
                        hidden: !me.qdevInfo || me.qdevInfo.devices.length !== 1 });
                    box.promptContainer.add([keep, purge]);
                    box.defaultButton = 2;
                    box.show({
                        title: gettext('Confirm'), icon: Ext.Msg.WARNING, buttons: Ext.Msg.YESNO, defaultFocus: 'no',
                        message: Ext.String.format(gettext('Are you sure you want to remove entry {0}'),
                            `'${Ext.htmlEncode(record.get('key') && me.rows[key] ? me.rows[key].header : `qdev-host (${id})`)}'`)
                            + (/^tb-/.test(((me.qdevInfo && me.qdevInfo.devices) || []).filter((d) => d.id === id).map((d) => d.plugin)[0] || '')
                                ? '<br>The device is hot-unplugged from the running VM.'
                                : '<br>The device is hot-unplugged and its process stopped.'),
                        callback: (answer) => {
                            if (answer !== 'yes') { return; }
                            const keepProcess = !keep.hidden && keep.getValue();
                            const purgePort = !purge.hidden && purge.getValue();
                            me.setLoading(gettext('Please wait...'));
                            const flags = [];
                            if (keepProcess) { flags.push('keep_process=1'); }
                            if (purgePort) { flags.push('purge_port=1'); }
                            request('DELETE', `/api/v1/vms/${vmid}/devices/${encodeURIComponent(id)}${flags.length ? `?${flags.join('&')}` : ''}`)
                                .then(showMessages)
                                .catch(showError)
                                .finally(() => { me.setLoading(false); shown = ''; refresh(); });
                        },
                    });
                    return undefined;
                };
            }

            // Add > qdev-host Device
            const addBtn = me.query('button').find((button) => button.menu && button.menu.down && button.menu.down('#addPci'));
            if (addBtn) {
                addBtn.menu.add({
                    text: 'qdev-host Device', itemId: 'addQdev', iconCls: 'fa fa-fw fa-microchip black', disabled: !mayEdit,
                    handler: () => {
                        const open = () => {
                            if (!me.qdevInfo) { showError(new Error(me.qdevError || 'qdev-host node service unavailable')); return; }
                            Ext.create('PVE.qdevHost.DeviceEdit', {
                                autoShow: true, qdevInfo: me.qdevInfo, qdevVmid: vmid, pveSelNode: me.pveSelNode,
                                listeners: { destroy: () => { shown = ''; refresh(); } },
                            });
                        };
                        if (me.qdevInfo) { open(); } else { refresh().then(open); }
                    },
                });

                // qdev-host: actions on the selected device, settings of the VM
                const selected = () => {
                    const record = me.getSelectionModel().getSelection()[0];
                    const key = record && record.data ? String(record.data.key) : '';
                    return ((me.qdevInfo && me.qdevInfo.devices) || []).find((d) => ROW_PREFIX + d.id === key);
                };
                const act = (method, path) => {
                    me.setLoading(gettext('Please wait...'));
                    return request(method, `/api/v1/vms/${vmid}/${path}`).then((result) => {
                        const messages = (result && result.messages) || [];
                        if (messages.length) { Ext.Msg.show({ title: 'qdev-host', msg: messages.map(Ext.htmlEncode).join('<br>'), buttons: Ext.Msg.OK, icon: Ext.Msg.INFO }); }
                    }).catch(showError).finally(() => { if (!me.destroyed) { me.setLoading(false); shown = ''; refresh(); } });
                };
                me.qdevAct = act;
                const settings = (edit, extra) => () => {
                    const win = edit({ qdevVmid: vmid }, me.qdevInfo, extra);
                    win.on('destroy', () => { if (!me.destroyed) { shown = ''; refresh(); } });
                    win.show();
                };
                const menuItem = (itemId, text, icon, handler) => ({ itemId, text, iconCls: `fa fa-fw fa-${icon} black`, handler });
                const menuBtn = Ext.create('Ext.button.Button', {
                    text: 'qdev-host', itemId: 'qdevMenu', hidden: !mayEdit, disabled: true,
                    menu: [
                        menuItem('qdevAttach', 'Attach the device', 'plug', () => { const d = selected(); if (d) { act('POST', `devices/${encodeURIComponent(d.id)}/attach`); } }),
                        menuItem('qdevDetach', 'Detach the device', 'eject', () => {
                            const d = selected();
                            if (!d) { return; }
                            Ext.Msg.confirm(gettext('Confirm'), `Detach ${Ext.htmlEncode(d.id)}? The running guest loses the device; it comes back at the next VM start.`,
                                (answer) => { if (answer === 'yes') { act('POST', `devices/${encodeURIComponent(d.id)}/detach`); } });
                        }),
                        menuItem('qdevDisk', 'Attach a host disk', 'hdd-o', () => {
                            me.setLoading(gettext('Please wait...'));
                            request('GET', `/api/v1/vms/${vmid}/disks`).then((disks) => settings(addDisk, disks)())
                                .catch(showError).finally(() => { if (!me.destroyed) { me.setLoading(false); } });
                        }),
                        '-',
                        menuItem('qdevBusEdit', 'TB bus', 'sitemap', settings(editBus)),
                        menuItem('qdevBusRemove', 'Remove the TB bus', 'trash-o', () => {
                            Ext.Msg.confirm(gettext('Confirm'), 'Remove the TB bus from this VM?', (answer) => { if (answer === 'yes') { act('DELETE', 'tb'); } });
                        }),
                        '-',
                        menuItem('qdevPolicies', 'Reboot and shutdown', 'power-off', settings(editPolicies)),
                        menuItem('qdevDisplays', 'Extra host displays', 'desktop', settings(editDisplays)),
                    ],
                });
                me.qdevMenuState = () => {
                    if (me.destroyed || menuBtn.destroyed) { return; }
                    const info = me.qdevInfo;
                    menuBtn.setDisabled(!(info && info.local && info.policies));
                    if (!info || !info.local) { return; }
                    const dev = selected();
                    const enable = (id, on) => menuBtn.menu.down(`#${id}`).setDisabled(!on);
                    const plugs = !!dev && dev.kind !== 'vhost-user-gpu' && !dev.addr && info.running;
                    enable('qdevAttach', plugs && dev.state !== 'attached');
                    enable('qdevDetach', !!dev && ((dev.state === 'process' && !(dev.addr && info.running)) || (plugs && dev.state === 'attached')));
                    enable('qdevDisk', info.may_extra && info.running && info.tb && info.tb.in_vm);
                    enable('qdevBusEdit', info.q35);
                    enable('qdevBusRemove', info.tb && (info.tb.enabled || info.tb.in_args) && info.tb.free && info.tb.free.length === info.tb.ports);
                };
                addBtn.ownerCt.add(menuBtn);
                me.mon(me.getSelectionModel(), 'selectionchange', me.qdevMenuState);
            }
        },
    });
    // ---- Bus selector in PVE's own PCI, Network and USB dialogs ---------------
    // "Standard" keeps PVE's behaviour.  "TB bus" sends the device to qdev-host, which puts
    // it on a hot-plug port of the VM's TB bus.  The TB rows of the panel open the same
    // dialogs: their settings are handed to the dialog as if they were in the VM config.
    const tbVmid = (win) => Number(win.pveSelNode && win.pveSelNode.data && win.pveSelNode.data.vmid);
    const tbFreeId = (info, prefix, taken) => {
        const used = new Set((info.devices || []).map((d) => d.id).concat(taken || []));
        let n = 0;
        while (used.has(`${prefix}${n}`)) { n++; }
        return `${prefix}${n}`;
    };
    const TB_TEXT = {
        pci: 'Passed through on a hot-plug port of the VM\'s TB bus (qdev-host): added to and removed from the '
            + 'running VM, Thunderbolt ACPI properties for macOS. Primary GPU and the PCI-Express flag do not apply.',
        net: 'On a hot-plug port of the VM\'s TB bus (qdev-host): added to and removed from the running VM, '
            + 'Thunderbolt ACPI properties for macOS. Models: VirtIO, Intel E1000E, VMware vmxnet3. The PVE '
            + 'firewall does not filter it.',
        usb: 'On a USB controller of the VM\'s TB bus (qdev-host): added to and removed from the running VM, '
            + 'also for guests such as macOS that do not take PVE\'s own USB hot-plug.',
    };
    const tbBusChoices = (kind, info) => {
        if (kind !== 'usb') { return [['tb', 'TB bus (qdev-host, hot-plug)']]; }
        const ctrls = (info.devices || []).filter((d) => d.plugin === 'tb-xhci');
        return ctrls.map((c) => [`tb:${c.id}`, `TB bus, USB controller ${c.id} (qdev-host, hot-plug)`])
            .concat([['tb:', 'TB bus, new USB controller (qdev-host, hot-plug)']]);
    };
    const tbEditDev = (win) => {
        const key = String(win.confid || '');
        if (!key.startsWith(ROW_PREFIX)) { return null; }
        const info = latestInfo[tbVmid(win)] || {};
        return (info.devices || []).find((d) => d.id === key.slice(ROW_PREFIX.length)) || { id: key.slice(ROW_PREFIX.length), missing: true };
    };
    // a TB device's args in the syntax of the dialog's VM config key
    const tbConfigValue = (kind, dev) => (kind === 'pci' ? `${dev.args},pcie=1` : dev.args);
    const tbFieldsFor = (win, kind, on) => {
        const names = { pci: ['x-vga', 'pcie'], net: ['firewall', 'disconnect'], usb: [] }[kind];
        names.forEach((name) => {
            const field = win.down(`[name=${name}]`);
            if (field) { field.setDisabled(on); }
        });
    };
    const tbAddSelector = (win, kind) => {
        const vmid = tbVmid(win);
        const info = latestInfo[vmid];
        const edit = win.qdevTbDev;
        if (!edit && !(info && info.local && info.q35)) { return; }
        const choices = edit
            ? [['tb', edit.plugin === 'tb-usb' ? `TB bus, USB controller ${edit.bus}` : `TB bus, port ${edit.bus}`]]
            : [['pve', gettext('Standard') + ' (PVE)']].concat(tbBusChoices(kind, info));
        const hint = Ext.create('Ext.form.field.Display', {
            itemId: 'qdevBusHint', userCls: 'pmx-hint', hidden: !edit, value: TB_TEXT[kind], padding: '0 0 6 0',
        });
        const combo = Ext.create('Ext.form.field.ComboBox', {
            itemId: 'qdevBus', fieldLabel: 'Bus', labelWidth: 100, submitValue: false, editable: false,
            queryMode: 'local', displayField: 'label', valueField: 'value', disabled: !!edit,
            value: choices[0][0], padding: '0 0 6 0',
            store: { fields: ['value', 'label'], data: choices.map((c) => ({ value: c[0], label: c[1] })) },
            listeners: {
                change: (field, value) => {
                    const on = value !== 'pve';
                    hint.setHidden(!on);
                    tbFieldsFor(win, kind, on);
                    if (on && info && info.tb && !info.tb.in_args) {
                        hint.setValue(`${TB_TEXT[kind]}<br>${TB_HINT}`);
                    }
                },
            },
        });
        win.formPanel.insert(0, [combo, hint]);
        if (edit) { tbFieldsFor(win, kind, true); }
    };
    const tbSubmit = (win, kind) => {
        const form = win.formPanel.getForm();
        if (!form.isValid()) { return; }
        const vmid = tbVmid(win);
        const info = latestInfo[vmid] || {};
        const values = win.getValues();
        const key = Object.keys(values).find((k) => k.startsWith(ROW_PREFIX) || /^(hostpci|net|usb)\d+$/.test(k));
        if (!key || !values[key]) { showError(new Error('the dialog gave no device settings')); return; }
        let args = values[key];
        if (kind === 'pci') {
            const p = PVE.Parser.parsePropertyString(args, 'host');
            if (p['x-vga'] && String(p['x-vga']) !== '0') { showError(new Error('Primary GPU needs the standard bus')); return; }
            delete p.pcie; delete p['x-vga'];
            const first = p.host !== undefined ? 'host' : 'mapping';
            args = [`${first}=${p[first]}`].concat(Object.keys(p).filter((k) => k !== first).map((k) => `${k}=${p[k]}`)).join(',');
        } else if (kind === 'net') {
            // the PVE firewall does not apply to TB bus devices
            args = args.split(',').filter((kv) => !/^firewall=/.test(kv)).join(',');
        }
        const edit = win.qdevTbDev;
        win.setLoading(gettext('Please wait...'));
        let call;
        if (edit) {
            call = request('PUT', `/api/v1/vms/${vmid}/devices/${encodeURIComponent(edit.id)}`, { args });
        } else {
            const bus = win.down('#qdevBus').getValue();
            const plugin = `tb-${kind}`;
            if (kind === 'usb') {
                const ctrl = bus.slice(3);
                const add = (ctrlId) => request('POST', `/api/v1/vms/${vmid}/devices`,
                    { id: tbFreeId(info, TB_KINDS[plugin].prefix), plugin, args, bus: ctrlId });
                if (ctrl) {
                    call = add(ctrl);
                } else {
                    const ctrlId = tbFreeId(info, TB_KINDS['tb-xhci'].prefix);
                    call = request('POST', `/api/v1/vms/${vmid}/devices`, { id: ctrlId, plugin: 'tb-xhci', args: '' })
                        .then((first) => add(ctrlId).then((second) => ({
                            messages: [].concat(first.messages || [], second.messages || []),
                        })));
                }
            } else {
                call = request('POST', `/api/v1/vms/${vmid}/devices`, { id: tbFreeId(info, TB_KINDS[plugin].prefix), plugin, args });
            }
        }
        call.then((result) => {
            win.setLoading(false);
            win.close();
            showMessages(result);
        }).catch((error) => {
            win.setLoading(false);
            showError(error);
        });
    };
    const tbOverride = (cls, kind) => {
        Ext.define(`PVE.qdevHost.${kind}EditOverlay`, {
            override: cls,
            initComponent: function () {
                const me = this;
                me.qdevTbDev = tbEditDev(me);
                me.callParent(arguments);
                if (me.qdevTbDev && me.qdevTbDev.missing) {
                    Ext.defer(() => { showError(new Error('The device list is not loaded yet; close this window and try again.')); me.close(); }, 1);
                    return;
                }
                tbAddSelector(me, kind);
            },
            load: function (options) {
                const me = this;
                const dev = me.qdevTbDev;
                if (dev && !dev.missing && options && options.success) {
                    const success = options.success;
                    options = Ext.apply({}, {
                        success: function (response, opts) {
                            response.result.data = Ext.apply({}, response.result.data, { [me.confid]: tbConfigValue(kind, dev) });
                            return success.call(this, response, opts);
                        },
                    }, options);
                }
                return me.callParent([options]);
            },
            submit: function () {
                const me = this;
                const bus = me.down('#qdevBus');
                if (me.qdevTbDev || (bus && bus.getValue() !== 'pve')) {
                    tbSubmit(me, kind);
                    return undefined;
                }
                return me.callParent(arguments);
            },
        });
    };
    tbOverride('PVE.qemu.PCIEdit', 'pci');
    tbOverride('PVE.qemu.NetworkEdit', 'net');
    tbOverride('PVE.qemu.USBEdit', 'usb');
})();
