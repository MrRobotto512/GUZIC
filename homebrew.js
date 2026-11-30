async function main() {
    const CWD = window.workingDir;

    return {
        mainText: "GuZic",
        secondaryText: 'Play your Google Drive music library',
        imgPath: baseURL + "/fs/" + CWD + '/assets/logo.png',
        onclick: async () => {
            return {
                path: CWD + '/guzic',
                cwd: CWD,
                args: ['--assets', CWD + '/assets',
                       '--data', CWD + '/data',
                       '--config', CWD + '/config.json']
            };
        }
    };
}
