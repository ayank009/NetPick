using System.Windows;
using System.Windows.Threading;

namespace NetPickUI;

public partial class App : System.Windows.Application
{
    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        DispatcherUnhandledException += (s, args) =>
        {
            System.Windows.MessageBox.Show("NetPickUI error:\n" + args.Exception.Message, "NetPick",
                MessageBoxButton.OK, MessageBoxImage.Error);
            args.Handled = true;
        };
    }
}
