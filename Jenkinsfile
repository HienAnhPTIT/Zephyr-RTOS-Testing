pipeline {
    agent { label 'windows-esp32' }

    options {
        disableConcurrentBuilds()
    }

    parameters {
        choice(name: 'ACTION', choices: ['run', 'retry', 'retry_case'], description: 'retry: retry selected cases by suite; retry_case: isolate each case in its own run')
        choice(name: 'TAG', choices: [
            'bcm',
            'bcm.comb_ign_off',
            'bcm.comb_ign_on',
            'bcm.seq_fsm',
            'bcm.fault_recovery',
            'bcm.conflict_chord',
            'bcm.timing_edge'
        ], description: 'Twister tag')
        choice(name: 'TARGET', choices: ['native_sim', 'esp32s3', 'compare_both'], description: 'Test target')
        string(name: 'SERIAL_PORT', defaultValue: '/dev/ttyACM0', description: 'Serial port visible inside the Zephyr container')
    }

    environment {
        BCM_ROOT = '/workspace/apps/automotive-bcm-zephyr'
        ZEPHYR_CONTAINER = 'zephyr-bcm-serial'     // ZEPHYR_CONTAINER = 'zephyr-bcm'
    }

    stages {
        stage('Resolve Tags') {
            steps {
                script {
                    // These values change during the Pipeline. Keep them out of
                    // Declarative `environment`, whose withEnv scope masks updates.
                    env.RETRY_SIM_CASES = ''
                    env.RETRY_HW_CASES = ''
                    env.TESTS_STARTED = 'false'
                    env.RETRY_MODE = params.ACTION == 'retry_case' ? 'case' : 'suite'
                    if (!(env.ZEPHYR_CONTAINER ==~ /[A-Za-z0-9][A-Za-z0-9_.-]*/)) {
                        error('Invalid Docker container name')
                    }
                    def selected = params.TAG
                    if (params.ACTION in ['retry', 'retry_case']) {
                        def findRetryArtifact = { reportName, containerPath, targetLabel ->
                            def candidate = currentBuild.previousBuild
                            while (candidate != null) {
                                def buildDir = "jenkins-${candidate.number}"
                                def artifact = "${buildDir}/${reportName}"
                                def summaryArtifact = "${buildDir}/summary_line.txt"
                                def summaryLine = fileExists(summaryArtifact) ? readFile(summaryArtifact).trim() : ''
                                if (fileExists(artifact) && summaryLine && summaryLine != 'No results') {
                                    def localArtifact = artifact.replace('/', '\\')
                                    bat "docker cp \"%WORKSPACE%\\${localArtifact}\" \"%ZEPHYR_CONTAINER%:${containerPath}\""
                                    def cases = bat(returnStdout: true, script: """@docker exec "%ZEPHYR_CONTAINER%" python3 "%BCM_ROOT%/scripts/retry_results.py" select ${containerPath}""").trim()
                                    if (cases) {
                                        echo "Using ${targetLabel} retry artifact from build #${candidate.number}: ${cases}"
                                        return [number: candidate.number, cases: cases]
                                    }
                                }
                                candidate = candidate.previousBuild
                            }
                            return null
                        }
                        if (params.TARGET in ['native_sim', 'compare_both']) {
                            def prior = findRetryArtifact('native_sim_twister_report.xml', '/tmp/bcm_retry_native.xml', 'native_sim')
                            if (prior == null) error('No previous native_sim artifact contains failed or skipped cases.')
                            env.RETRY_SIM_CASES = prior.cases
                            bat '''@docker exec "%ZEPHYR_CONTAINER%" sh -c "printf '%s' '%RETRY_SIM_CASES%' > /tmp/bcm_retry_native_cases.txt"'''
                        }
                        if (params.TARGET in ['esp32s3', 'compare_both']) {
                            def prior = findRetryArtifact('esp32s3_twister_report.xml', '/tmp/bcm_retry_hw.xml', 'ESP32-S3')
                            if (prior == null) error('No previous ESP32-S3 artifact contains failed or skipped cases.')
                            env.RETRY_HW_CASES = prior.cases
                            bat '''@docker exec "%ZEPHYR_CONTAINER%" sh -c "printf '%s' '%RETRY_HW_CASES%' > /tmp/bcm_retry_hw_cases.txt"'''
                        }
                    }
                    if (params.ACTION in ['retry', 'retry_case']) {
                        def groups = [
                            [tag: 'bcm.comb_ign_off', first: 1, last: 32],
                            [tag: 'bcm.comb_ign_on', first: 33, last: 64],
                            [tag: 'bcm.seq_fsm', first: 65, last: 100],
                            [tag: 'bcm.fault_recovery', first: 101, last: 128],
                            [tag: 'bcm.conflict_chord', first: 129, last: 148],
                            [tag: 'bcm.timing_edge', first: 149, last: 160],
                        ]
                        def tagsForCases = { String cases ->
                            def ids = (cases ?: '').split(',').findAll { it }.collect {
                                it.replaceAll(/[^0-9]/, '').toInteger()
                            }
                            groups.findAll { group -> ids.any { it >= group.first && it <= group.last } }
                                  .collect { it.tag }
                        }
                        def simTags = tagsForCases(env.RETRY_SIM_CASES)
                        def hwTags = tagsForCases(env.RETRY_HW_CASES)
                        env.TWISTER_TAG_ARGS = (params.TARGET in ['native_sim', 'compare_both'] ? simTags : hwTags)
                            .collect { "--tag ${it}" }.join(' ')
                        env.TWISTER_TAGS_CSV = hwTags.join(',')
                    } else {
                        def tagList = selected.split(',').collect { it.trim() }.findAll { it }
                        env.TWISTER_TAG_ARGS = tagList.collect { "--tag ${it}" }.join(' ')
                        env.TWISTER_TAGS_CSV = tagList.join(',')
                    }
                    def summaryDirs = []
                    if (params.TARGET in ['native_sim', 'compare_both']) summaryDirs << 'out_sim'
                    if (params.TARGET in ['esp32s3', 'compare_both']) summaryDirs << 'out_hw'
                    env.SUMMARY_DIR_ARGS = summaryDirs.collect { '"' + env.BCM_ROOT + '/' + it + '"' }.join(' ')
                    echo "ACTION=${params.ACTION} | TARGET=${params.TARGET} | TAGS=${env.TWISTER_TAG_ARGS}"
                }
            }
        }

        stage('Test native_sim') {
            when { expression { params.TARGET in ['native_sim', 'compare_both'] } }
            steps {
                script {
                    if (params.ACTION != 'run' && !env.RETRY_SIM_CASES) {
                        error('Retry case list for native_sim is empty; refusing to run the full suite.')
                    }
                    if (params.ACTION != 'run') echo "Running native_sim retry cases: ${env.RETRY_SIM_CASES}"
                    env.TESTS_STARTED = 'true'
                }
                script {
                    if (params.ACTION == 'retry_case') {
                        bat """
                            docker exec -w /opt/toolchains -e ZEPHYR_BASE=/opt/toolchains/zephyr "%ZEPHYR_CONTAINER%" /opt/venv/bin/python3 "%BCM_ROOT%/scripts/run_native_retry_cases.py" --root "%BCM_ROOT%" --out "%BCM_ROOT%/out_sim" --cases "${env.RETRY_SIM_CASES}"
                            @set TEST_EXIT=%ERRORLEVEL%
                            docker exec "%ZEPHYR_CONTAINER%" python3 "%BCM_ROOT%/scripts/retry_results.py" merge /tmp/bcm_retry_native.xml "%BCM_ROOT%/out_sim/twister.json" /tmp/bcm_retry_native_cases.txt "%BCM_ROOT%/out_sim"
                            @if errorlevel 1 exit /b 1
                            @exit /b %TEST_EXIT%
                        """
                    } else {
                        bat '''
                    @docker exec "%ZEPHYR_CONTAINER%" rm -rf "%BCM_ROOT%/out_sim"
                    @if errorlevel 1 exit /b 1
                    docker exec -w /opt/toolchains -e ZEPHYR_BASE=/opt/toolchains/zephyr "%ZEPHYR_CONTAINER%" west twister -T "%BCM_ROOT%/tests" -p native_sim/native/64 %TWISTER_TAG_ARGS% -O "%BCM_ROOT%/out_sim" -x DTC_OVERLAY_FILE=%BCM_ROOT%/boards/native_sim.overlay -x BCM_RETRY_CASES=%RETRY_SIM_CASES%
                    @set TEST_EXIT=%ERRORLEVEL%
                    @if not "%ACTION%"=="run" docker exec "%ZEPHYR_CONTAINER%" python3 "%BCM_ROOT%/scripts/retry_results.py" merge /tmp/bcm_retry_native.xml "%BCM_ROOT%/out_sim/twister.json" /tmp/bcm_retry_native_cases.txt "%BCM_ROOT%/out_sim"
                    @if errorlevel 1 exit /b 1
                    @exit /b %TEST_EXIT%
                '''
                    }
                }
            }
        }

        stage('Test ESP32-S3 Hardware') {
            when { expression { params.TARGET in ['esp32s3', 'compare_both'] } }
            steps {
                script {
                    if (params.ACTION != 'run' && !env.RETRY_HW_CASES) {
                        error('Retry case list for ESP32-S3 is empty; refusing to run the full suite.')
                    }
                    if (params.ACTION != 'run') echo "Running ESP32-S3 retry cases (${env.RETRY_MODE}): ${env.RETRY_HW_CASES}"
                    env.TESTS_STARTED = 'true'
                }
                bat '''
                    docker exec -w /opt/toolchains -e ZEPHYR_BASE=/opt/toolchains/zephyr "%ZEPHYR_CONTAINER%" /opt/venv/bin/python3 "%BCM_ROOT%/scripts/run_hw_twister.py" --root "%BCM_ROOT%" --out "%BCM_ROOT%/out_hw" --serial "%SERIAL_PORT%" --tags "%TWISTER_TAGS_CSV%" --retry-cases "%RETRY_HW_CASES%" --retry-mode "%RETRY_MODE%"
                    @set TEST_EXIT=%ERRORLEVEL%
                    @if not "%ACTION%"=="run" docker exec "%ZEPHYR_CONTAINER%" python3 "%BCM_ROOT%/scripts/retry_results.py" merge /tmp/bcm_retry_hw.xml "%BCM_ROOT%/out_hw/twister.json" /tmp/bcm_retry_hw_cases.txt "%BCM_ROOT%/out_hw"
                    @if errorlevel 1 exit /b 1
                    @exit /b %TEST_EXIT%
                '''
            }
        }

        stage('Compare Report') {
            when { expression { params.TARGET == 'compare_both' } }
            steps {
                bat '''
                    docker exec -w "%BCM_ROOT%" "%ZEPHYR_CONTAINER%" python3 "%BCM_ROOT%/scripts/compare_twister.py" "%BCM_ROOT%/out_sim" "%BCM_ROOT%/out_hw" "%BCM_ROOT%/manual_baseline.csv"
                '''
            }
        }
    }

    post {
        always {
            script {
                if (env.TESTS_STARTED == 'true') {
                int reportCode = bat(returnStatus: true, script: '''
                    @docker exec -w "%BCM_ROOT%" "%ZEPHYR_CONTAINER%" python3 "%BCM_ROOT%/scripts/summarize_twister.py" summary %SUMMARY_DIR_ARGS%
                    @if not exist "%WORKSPACE%\\jenkins-%BUILD_NUMBER%" mkdir "%WORKSPACE%\\jenkins-%BUILD_NUMBER%"
                    docker cp "%ZEPHYR_CONTAINER%:%BCM_ROOT%/summary_report.md" "%WORKSPACE%\\jenkins-%BUILD_NUMBER%\\summary_report.md"
                    @if errorlevel 1 exit /b 1
                    docker cp "%ZEPHYR_CONTAINER%:%BCM_ROOT%/summary_line.txt" "%WORKSPACE%\\jenkins-%BUILD_NUMBER%\\summary_line.txt"
                    @if errorlevel 1 exit /b 1
                ''')
                if (reportCode != 0) {
                    unstable("Could not generate summary report (exit ${reportCode}).")
                }
                if (params.TARGET in ['native_sim', 'compare_both']) {
                    int simCopyCode = bat(returnStatus: true, script: '''
                        docker cp "%ZEPHYR_CONTAINER%:%BCM_ROOT%/out_sim/twister_report.xml" "%WORKSPACE%\\jenkins-%BUILD_NUMBER%\\native_sim_twister_report.xml"
                        @if errorlevel 1 exit /b 1
                        docker cp "%ZEPHYR_CONTAINER%:%BCM_ROOT%/out_sim/twister.json" "%WORKSPACE%\\jenkins-%BUILD_NUMBER%\\native_sim_twister.json"
                    ''')
                    if (simCopyCode != 0) {
                        unstable("Could not collect native_sim Twister reports (exit ${simCopyCode}).")
                    }
                }
                if (params.TARGET in ['esp32s3', 'compare_both']) {
                    int hwCopyCode = bat(returnStatus: true, script: '''
                        docker cp "%ZEPHYR_CONTAINER%:%BCM_ROOT%/out_hw/twister_report.xml" "%WORKSPACE%\\jenkins-%BUILD_NUMBER%\\esp32s3_twister_report.xml"
                        @if errorlevel 1 exit /b 1
                        docker cp "%ZEPHYR_CONTAINER%:%BCM_ROOT%/out_hw/twister.json" "%WORKSPACE%\\jenkins-%BUILD_NUMBER%\\esp32s3_twister.json"
                        @if errorlevel 1 exit /b 1
                        @if "%TARGET%"=="compare_both" docker cp "%ZEPHYR_CONTAINER%:%BCM_ROOT%/comparison_report.md" "%WORKSPACE%\\jenkins-%BUILD_NUMBER%\\comparison_report.md"
                    ''')
                    if (hwCopyCode != 0) {
                        unstable("Could not collect ESP32-S3 Twister reports (exit ${hwCopyCode}).")
                    }
                }
                if (fileExists("jenkins-${env.BUILD_NUMBER}/summary_line.txt")) {
                    currentBuild.description = readFile("jenkins-${env.BUILD_NUMBER}/summary_line.txt").trim()
                }
                } else {
                    echo('No tests ran; skipping report collection so stale container reports are not archived.')
                }
            }
            junit allowEmptyResults: true, testResults: "jenkins-${env.BUILD_NUMBER}/*_twister_report.xml"
            archiveArtifacts allowEmptyArchive: true, artifacts: "jenkins-${env.BUILD_NUMBER}/**/*"
        }
    }
}
