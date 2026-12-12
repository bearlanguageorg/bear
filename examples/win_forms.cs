// rivr - examples/win_forms: the C# side of win_forms.rv: the window's
// controls, their events handed to the rivr function, and the functions it
// calls for the controls. What the program does is not here.
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

using System;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;

public static class WinForms {
    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate void Event(int control, int value);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate int GetText(int control, IntPtr text, int size);

    [UnmanagedFunctionPointer(CallingConvention.StdCall)]
    delegate void SetText(int control, IntPtr text, int size);

    // the controls by their numbers in win_forms.rv (0 is the start's event)
    const int Start = 0, Input = 1, Kind = 2, Hash = 3, Result = 4;
    static Control[] controls;

    // referenced for as long as rivr calls them: the collector frees a
    // delegate without a reference, and its function pointer with it
    static GetText getText = Get;
    static SetText setText = Set, addItem = Add;

    // the control's text as UTF-8: its bytes, of which size are copied
    static int Get(int control, IntPtr text, int size) {
        byte[] b = Encoding.UTF8.GetBytes(controls[control].Text);
        if (size > 0)
            Marshal.Copy(b, 0, text, Math.Min(size, b.Length));
        return b.Length;
    }

    static string Text(IntPtr text, int size) {
        byte[] b = new byte[size];
        Marshal.Copy(text, b, 0, size);
        return Encoding.UTF8.GetString(b);
    }

    static void Set(int control, IntPtr text, int size) {
        controls[control].Text = Text(text, size);
    }

    static void Add(int control, IntPtr text, int size) {
        ((ComboBox)controls[control]).Items.Add(Text(text, size));
    }

    // The runtime's host calls a method of this form. link is the address of
    // win_forms.rv's Link: its event function, then room for ours, a flag
    public static int Run(string link) {
        IntPtr p = new IntPtr(unchecked((long)ulong.Parse(link)));
        int w = IntPtr.Size;
        Event ev = (Event)Marshal.GetDelegateForFunctionPointer(Marshal.ReadIntPtr(p), typeof(Event));
        Marshal.WriteIntPtr(p, w, Marshal.GetFunctionPointerForDelegate(getText));
        Marshal.WriteIntPtr(p, 2 * w, Marshal.GetFunctionPointerForDelegate(setText));
        Marshal.WriteIntPtr(p, 3 * w, Marshal.GetFunctionPointerForDelegate(addItem));
        bool test = Marshal.ReadInt32(p, 4 * w) != 0;

        Application.EnableVisualStyles();
        Form form = new Form { Text = "rivr and Windows Forms", AutoSize = true,
                               AutoSizeMode = AutoSizeMode.GrowAndShrink, Padding = new Padding(8) };
        FlowLayoutPanel rows = new FlowLayoutPanel { FlowDirection = FlowDirection.TopDown, AutoSize = true };
        FlowLayoutPanel row = new FlowLayoutPanel { AutoSize = true };
        TextBox input = new TextBox { Width = 30 * form.Font.Height };
        ComboBox kind = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        Button hash = new Button { AutoSize = true };
        TextBox result = new TextBox { ReadOnly = true, Width = input.Width };
        controls = new Control[] { null, input, kind, hash, result };
        row.Controls.AddRange(new Control[] { kind, hash });
        rows.Controls.AddRange(new Control[] { input, row, result });
        form.Controls.Add(rows);
        form.AcceptButton = hash;

        ev(Start, 0);
        kind.SelectedIndexChanged += delegate { ev(Kind, kind.SelectedIndex); };
        hash.Click += delegate { ev(Hash, 0); };
        kind.SelectedIndex = 0;
        if (!test) {
            Application.Run(form);
            return 0;
        }
        form.Show();
        input.Text = "rivr";
        hash.PerformClick();
        for (int k = 1; k < kind.Items.Count; k++)
            kind.SelectedIndex = k;
        form.Close();
        return 0;
    }
}
