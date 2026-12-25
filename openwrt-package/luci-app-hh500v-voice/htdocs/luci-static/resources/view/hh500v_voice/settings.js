'use strict';
'require view';
'require form';

return view.extend({
	render: function() {
		var m, s, o;

		m = new form.Map('hh500v_voice', _('HH500V Voice'),
			_('Configure the HH500V voice driver: AT settings applied to the modem ' +
			  'and how they are reapplied after a reconnect.'));

		s = m.section(form.NamedSection, 'main', 'hh500v_voice', _('General'));
		s.addremove = false;

		o = s.option(form.Flag, 'enabled', _('Enabled'),
			_('Enable the HH500V voice driver.'));
		o.rmempty = false;

		o = s.option(form.Flag, 'reapply_on_reconnect', _('Reapply on reconnect'),
			_('Reapply the voice settings whenever the modem reconnects.'));
		o.rmempty = false;

		o = s.option(form.Value, 'apply_tries', _('Apply tries'),
			_('Number of attempts to apply each setting.'));
		o.datatype = 'uinteger';
		o.default = '20';
		o.placeholder = '20';

		o = s.option(form.Value, 'apply_retry_ms', _('Apply retry interval (ms)'),
			_('Delay in milliseconds between apply attempts.'));
		o.datatype = 'uinteger';
		o.default = '500';
		o.placeholder = '500';

		s = m.section(form.GridSection, 'setting', _('Applied settings'),
			_('AT settings applied to the modem.'));
		s.anonymous = true;
		s.addremove = true;
		s.sortable = true;

		o = s.option(form.ListValue, 'name', _('Name'),
			_('The AT setting name.'));
		o.value('ZVOICETYPE', 'ZVOICETYPE');
		o.value('ZCIDMODE', 'ZCIDMODE');
		o.value('ZSIPSRV', 'ZSIPSRV');
		o.value('ZSIPACC', 'ZSIPACC');
		o.value('ZSIPRULE', 'ZSIPRULE');

		o = s.option(form.Value, 'value', _('Value'),
			_('The value for this setting.'));

		return m.render();
	}
});
